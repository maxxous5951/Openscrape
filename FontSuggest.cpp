//******************************************************************************
//
// This file is part of the OpenHoldem project
//    Source code:           https://github.com/OpenHoldem/openholdembot/
//    Forums:                http://www.maxinmontreal.com/forums/index.php
//    Licensed under GPL v3: http://www.gnu.org/licenses/gpl.html
//
//******************************************************************************
//
// Purpose: Suggests the character of an unknown glyph from font files,
//   see FontSuggest.h
//
//******************************************************************************

#include "stdafx.h"
#include "FontSuggest.h"

#include <algorithm>
#include <functional>
#include <math.h>
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

namespace {

const int kMinPixelSize = 6;
const int kMaxPixelSize = 44;
const int kMaxGlyphSide = 31;			// MAX_SINGLE_CHAR_WIDTH, a column has 32 bits

// Renderings of one character: 0 = aliased, 1..3 = anti-aliased with the pixel
// set when at least 25 / 50 / 75 % of it is covered. Which one is right depends
// on the client and on the colour thresholds of the transform of the region.
const int kVariantsPerSize = 4;
const int kSmoothThreshold[kVariantsPerSize] = { 128, 64, 128, 192 };

int PopCount(unsigned int v) {
	v = v - ((v >> 1) & 0x55555555u);
	v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
	return (int)((((v + (v >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24);
}

unsigned ReadBE16(const unsigned char *p) {
	return ((unsigned)p[0] << 8) | (unsigned)p[1];
}

unsigned ReadBE32(const unsigned char *p) {
	return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | (unsigned)p[3];
}

std::wstring ToWide(const std::string &ansi) {
	if (ansi.empty()) return std::wstring();
	const int length = ::MultiByteToWideChar(CP_ACP, 0, ansi.c_str(), (int)ansi.size(), NULL, 0);
	if (length <= 0) return std::wstring();
	std::wstring wide((size_t)length, L'\0');
	::MultiByteToWideChar(CP_ACP, 0, ansi.c_str(), (int)ansi.size(), &wide[0], length);
	return wide;
}

std::string ToAnsi(const std::wstring &wide) {
	if (wide.empty()) return std::string();
	const int length = ::WideCharToMultiByte(CP_ACP, 0, wide.c_str(), (int)wide.size(), NULL, 0, NULL, NULL);
	if (length <= 0) return std::string();
	std::string ansi((size_t)length, '\0');
	::WideCharToMultiByte(CP_ACP, 0, wide.c_str(), (int)wide.size(), &ansi[0], length, NULL, NULL);
	return ansi;
}

std::string FileTitle(const std::string &path) {
	size_t start = path.find_last_of("\\/");
	start = (start == std::string::npos) ? 0 : start + 1;
	std::string name = path.substr(start);
	const size_t dot = name.find_last_of('.');
	if (dot != std::string::npos && dot > 0) name.erase(dot);
	return name;
}

bool ReadWholeFile(const std::string &path, std::vector<unsigned char> *data) {
	const std::wstring wide_path = ToWide(path);
	HANDLE file = ::CreateFileW(wide_path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE) return false;
	LARGE_INTEGER size;
	size.QuadPart = 0;
	bool ok = false;
	if (::GetFileSizeEx(file, &size) && size.QuadPart >= 16 && size.QuadPart <= (LONGLONG)(128 * 1024 * 1024)) {
		data->assign((size_t)size.QuadPart, 0);
		size_t done = 0;
		ok = true;
		while (done < data->size()) {
			DWORD got = 0;
			const DWORD want = (DWORD)std::min<size_t>(data->size() - done, 16 * 1024 * 1024);
			if (!::ReadFile(file, &(*data)[done], want, &got, NULL) || got == 0) { ok = false; break; }
			done += got;
		}
	}
	::CloseHandle(file);
	return ok;
}

// Family and style of a ttf / otf / ttc file (name table, name ids 1 and 2),
// the names GDI knows the font by.
bool ReadFontNames(const std::string &path, std::wstring *family, std::wstring *style) {
	std::vector<unsigned char> data;
	if (!ReadWholeFile(path, &data)) return false;
	size_t base = 0;
	if (memcmp(&data[0], "ttcf", 4) == 0) {		// collection: the first font
		base = ReadBE32(&data[12]);
		if (base + 12 > data.size()) return false;
	}
	const unsigned table_count = ReadBE16(&data[base + 4]);
	size_t name_offset = 0;
	for (unsigned i = 0; i < table_count; ++i) {
		const size_t record = base + 12 + 16 * (size_t)i;
		if (record + 16 > data.size()) return false;
		if (memcmp(&data[record], "name", 4) == 0) {
			name_offset = ReadBE32(&data[record + 8]);
			break;
		}
	}
	if (name_offset == 0 || name_offset + 6 > data.size()) return false;
	const unsigned record_count = ReadBE16(&data[name_offset + 2]);
	const size_t string_base = name_offset + ReadBE16(&data[name_offset + 4]);

	for (int pass = 0; pass < 2; ++pass) {
		const unsigned wanted_id = (pass == 0) ? 1u : 2u;
		std::wstring *target = (pass == 0) ? family : style;
		int best_rank = -1;
		for (unsigned i = 0; i < record_count; ++i) {
			const size_t record = name_offset + 6 + 12 * (size_t)i;
			if (record + 12 > data.size()) break;
			const unsigned platform = ReadBE16(&data[record]);
			const unsigned language = ReadBE16(&data[record + 4]);
			const unsigned id = ReadBE16(&data[record + 6]);
			const unsigned length = ReadBE16(&data[record + 8]);
			const unsigned offset = ReadBE16(&data[record + 10]);
			if (id != wanted_id || length == 0) continue;
			const size_t start = string_base + offset;
			if (start + length > data.size()) continue;
			int rank = -1;		// Windows English > Windows > Unicode > Macintosh
			if (platform == 3) rank = (language == 0x0409) ? 3 : 2;
			else if (platform == 0) rank = 1;
			else if (platform == 1) rank = 0;
			if (rank <= best_rank) continue;
			std::wstring text;
			if (platform == 1) {
				for (unsigned k = 0; k < length; ++k) text.push_back((wchar_t)data[start + k]);
			} else {
				for (unsigned k = 0; k + 1 < length; k += 2) text.push_back((wchar_t)ReadBE16(&data[start + k]));
			}
			best_rank = rank;
			*target = text;
		}
		if (pass == 0 && best_rank < 0) return false;
		if (pass == 1 && best_rank < 0) style->clear();
	}
	return !family->empty();
}

bool ContainsNoCase(const std::wstring &text, const wchar_t *needle) {
	std::wstring lower = text;
	for (size_t i = 0; i < lower.size(); ++i) lower[i] = (wchar_t)::towlower(lower[i]);
	return lower.find(needle) != std::wstring::npos;
}

HFONT MakeFont(const std::wstring &family, bool bold, bool italic, int pixel_size, bool smooth) {
	LOGFONTW lf;
	ZeroMemory(&lf, sizeof(lf));
	lf.lfHeight = -pixel_size;
	lf.lfWeight = bold ? FW_BOLD : FW_NORMAL;
	lf.lfItalic = italic ? TRUE : FALSE;
	lf.lfCharSet = DEFAULT_CHARSET;
	lf.lfOutPrecision = OUT_TT_ONLY_PRECIS;
	lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
	lf.lfQuality = smooth ? ANTIALIASED_QUALITY : NONANTIALIASED_QUALITY;
	lf.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
	wcsncpy_s(lf.lfFaceName, LF_FACESIZE, family.c_str(), _TRUNCATE);
	return ::CreateFontIndirectW(&lf);
}

void RenderChar(HDC dc, HFONT font, wchar_t wide, void *bits, size_t bytes) {
	::SelectObject(dc, font);
	memset(bits, 0xFF, bytes);						// white
	::TextOutW(dc, 6, 4, &wide, 1);					// black
	::GdiFlush();
}

// Black text on white (32 bit pixels) -> columns of the glyph, same representation
// as the fonts of the tablemap: bit 0 = lowest row of the glyph, no empty edges.
bool ExtractGlyph(const unsigned char *bits, int cell_width, int cell_height, int threshold,
	std::vector<unsigned int> *columns, int *width, int *height) {
	int x_min = cell_width, x_max = -1, y_min = cell_height, y_max = -1;
	for (int y = 0; y < cell_height; ++y) {
		const unsigned char *row = bits + (size_t)y * cell_width * 4;
		for (int x = 0; x < cell_width; ++x) {
			const unsigned char *p = row + (size_t)x * 4;
			const int coverage = 255 - (p[0] + p[1] + p[2]) / 3;
			if (coverage >= threshold) {
				if (x < x_min) x_min = x;
				if (x > x_max) x_max = x;
				if (y < y_min) y_min = y;
				if (y > y_max) y_max = y;
			}
		}
	}
	if (x_max < 0) return false;
	*width = x_max - x_min + 1;
	*height = y_max - y_min + 1;
	if (*width > kMaxGlyphSide || *height > kMaxGlyphSide) return false;
	columns->assign((size_t)*width, 0u);
	for (int y = y_min; y <= y_max; ++y) {
		const unsigned char *row = bits + (size_t)y * cell_width * 4;
		for (int x = x_min; x <= x_max; ++x) {
			const unsigned char *p = row + (size_t)x * 4;
			const int coverage = 255 - (p[0] + p[1] + p[2]) / 3;
			if (coverage >= threshold) (*columns)[(size_t)(x - x_min)] |= (1u << (y_max - y));
		}
	}
	return true;
}

// true if this shape was not yet seen for this character at this size
bool IsNewShape(std::vector<std::vector<unsigned int> > *seen, int width, int height,
	const std::vector<unsigned int> &columns) {
	std::vector<unsigned int> key;
	key.push_back((unsigned)width);
	key.push_back((unsigned)height);
	key.insert(key.end(), columns.begin(), columns.end());
	for (size_t i = 0; i < seen->size(); ++i) {
		if ((*seen)[i] == key) return false;
	}
	seen->push_back(key);
	return true;
}

// Overlap of two glyphs (pixels in both / pixels in one of them),
// the second one shifted by dx columns and dy rows.
double Overlap(const unsigned int *a, int a_width, const unsigned int *b, int b_width, int dx, int dy) {
	int inter = 0, uni = 0;
	const int first = std::min(0, dx);
	const int last = std::max(a_width, b_width + dx);
	for (int i = first; i < last; ++i) {
		const unsigned int u = (i >= 0 && i < a_width) ? a[i] : 0u;
		const int j = i - dx;
		unsigned int c = (j >= 0 && j < b_width) ? b[j] : 0u;
		if (dy > 0) c <<= dy;
		else if (dy < 0) c >>= -dy;
		inter += PopCount(u & c);
		uni += PopCount(u | c);
	}
	return uni > 0 ? (double)inter / (double)uni : 0.0;
}

bool IsNumericChar(char ch) {
	const unsigned char u = (unsigned char)ch;
	return (ch >= '0' && ch <= '9') || ch == '.' || ch == ',' || ch == '$' || ch == '-'
		|| u == 0x80 || u == 0xA3;		// euro and pound of the Western code page
}

// Characters that only differ by their size or by tiny details. Without a baseline
// the shape alone can't tell them apart, so a close runner-up of this kind
// makes the suggestion "ambiguous" (shown, but not prefilled).
bool AreLookalikes(char a, char b) {
	if (a == b) return false;
	if (tolower((unsigned char)a) == tolower((unsigned char)b)) return true;		// o O, c C ...
	static const char *k_groups[] = { "0Oo", "1lIi|!", "5Ss", "2Zz", "8B", "6bG", "9gq", ",.;:", "-_",
		"uUvV", "wW", "xX", "yY", "kK", "pP", "mM", "nh", "fF", "tT", "jJ" };
	for (size_t i = 0; i < sizeof(k_groups) / sizeof(k_groups[0]); ++i) {
		if (strchr(k_groups[i], a) != NULL && strchr(k_groups[i], b) != NULL) return true;
	}
	return false;
}

}  // namespace

// ---------------------------------------------------------------------------

CFontSuggest &FontSuggest() {
	static CFontSuggest instance;
	return instance;
}

CFontSuggest::CFontSuggest() : _built(false) {
}

CFontSuggest::~CFontSuggest() {
	Unload();
}

void CFontSuggest::Unload() {
	for (size_t i = 0; i < _faces.size(); ++i) {
		::RemoveFontResourceExW(ToWide(_faces[i].path).c_str(), FR_PRIVATE, 0);
	}
	_faces.clear();
	_candidates.clear();
	_pool.clear();
	_votes_style.clear();
	_votes_size.clear();
	_built = false;
}

bool CFontSuggest::VerifyFace(const SFace &face) {
	HDC screen = ::GetDC(NULL);
	HDC dc = ::CreateCompatibleDC(screen);
	bool ok = false;
	if (dc != NULL) {
		HFONT font = MakeFont(face.family, face.bold, face.italic, 16, true);
		if (font != NULL) {
			HGDIOBJ old_font = ::SelectObject(dc, font);
			wchar_t name[LF_FACESIZE + 1] = { 0 };
			if (::GetTextFaceW(dc, LF_FACESIZE, name) > 0) {
				ok = (_wcsicmp(name, face.family.c_str()) == 0);
			}
			::SelectObject(dc, old_font);
			::DeleteObject(font);
		}
		::DeleteDC(dc);
	}
	::ReleaseDC(NULL, screen);
	return ok;
}

int CFontSuggest::LoadFiles(const std::vector<std::string> &paths, std::string *report) {
	Unload();
	_requested = paths;
	std::string text;
	for (size_t i = 0; i < paths.size(); ++i) {
		SFace face;
		face.path = paths[i];
		face.title = FileTitle(paths[i]);
		face.bold = face.italic = false;
		std::wstring style;
		if (!ReadFontNames(paths[i], &face.family, &style)) {
			text += face.title + ": not a readable ttf / otf file\n";
			continue;
		}
		if (face.family.size() >= (size_t)LF_FACESIZE) {
			text += face.title + ": font name too long for GDI\n";
			continue;
		}
		face.bold = ContainsNoCase(style, L"bold");
		face.italic = ContainsNoCase(style, L"italic") || ContainsNoCase(style, L"oblique");
		if (::AddFontResourceExW(ToWide(paths[i]).c_str(), FR_PRIVATE, 0) <= 0) {
			text += face.title + ": Windows could not load it\n";
			continue;
		}
		if (!VerifyFace(face)) {
			::RemoveFontResourceExW(ToWide(paths[i]).c_str(), FR_PRIVATE, 0);
			text += face.title + ": Windows does not use it as '" + ToAnsi(face.family) + "'\n";
			continue;
		}
		text += face.title + ": loaded as '" + ToAnsi(face.family) + "'"
			+ (face.bold ? " bold" : "") + (face.italic ? " italic" : "") + "\n";
		_faces.push_back(face);
	}
	if (report != NULL) *report = text;
	return (int)_faces.size();
}

void CFontSuggest::AddCandidate(char ch, int style_id, int width, int height,
	const std::vector<unsigned int> &columns) {
	SCandidate candidate;
	candidate.ch = ch;
	candidate.width = (unsigned char)width;
	candidate.height = (unsigned char)height;
	candidate.style_id = style_id;
	candidate.offset = _pool.size();
	_pool.insert(_pool.end(), columns.begin(), columns.end());
	_candidates.push_back(candidate);
}

void CFontSuggest::EnsureBuilt() {
	if (_built) return;
	HCURSOR old_cursor = ::SetCursor(::LoadCursor(NULL, IDC_WAIT));
	Build();
	::SetCursor(old_cursor);
}

void CFontSuggest::Build() {
	_candidates.clear();
	_pool.clear();
	_built = true;
	if (_faces.empty()) return;

	HDC screen = ::GetDC(NULL);
	HDC dc = ::CreateCompatibleDC(screen);
	if (dc == NULL) {
		::ReleaseDC(NULL, screen);
		return;
	}
	::SetBkMode(dc, TRANSPARENT);
	::SetTextColor(dc, RGB(0, 0, 0));
	::SetTextAlign(dc, TA_TOP | TA_LEFT);

	// The characters that can end up in a font of the tablemap (ANSI code page)
	std::vector<std::pair<char, wchar_t> > all_chars;
	for (int c = 33; c <= 126; ++c) all_chars.push_back(std::make_pair((char)c, (wchar_t)c));
	for (int c = 128; c <= 255; ++c) {
		const char ansi = (char)c;
		wchar_t wide = 0;
		if (::MultiByteToWideChar(CP_ACP, 0, &ansi, 1, &wide, 1) == 1 && wide >= 0x00A1) {
			all_chars.push_back(std::make_pair(ansi, wide));
		}
	}

	for (size_t face_index = 0; face_index < _faces.size(); ++face_index) {
		const SFace &face = _faces[face_index];

		// Only the characters the font really has (no replacement by another font)
		std::vector<std::pair<char, wchar_t> > chars;
		{
			HFONT probe = MakeFont(face.family, face.bold, face.italic, 16, true);
			HGDIOBJ old_font = ::SelectObject(dc, probe);
			for (size_t i = 0; i < all_chars.size(); ++i) {
				WORD glyph_index = 0xFFFF;
				const wchar_t wide = all_chars[i].second;
				if (::GetGlyphIndicesW(dc, &wide, 1, &glyph_index, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR
					&& glyph_index != 0xFFFF) {
					chars.push_back(all_chars[i]);
				}
			}
			::SelectObject(dc, old_font);
			::DeleteObject(probe);
		}

		for (int px = kMinPixelSize; px <= kMaxPixelSize; ++px) {
			const int cell_width = (px * 3) / 2 + 12;
			const int cell_height = px * 2 + 8;
			BITMAPINFO info;
			ZeroMemory(&info, sizeof(info));
			info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
			info.bmiHeader.biWidth = cell_width;
			info.bmiHeader.biHeight = -cell_height;		// top-down
			info.bmiHeader.biPlanes = 1;
			info.bmiHeader.biBitCount = 32;
			info.bmiHeader.biCompression = BI_RGB;
			void *bits = NULL;
			HBITMAP bitmap = ::CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
			if (bitmap == NULL || bits == NULL) {
				if (bitmap != NULL) ::DeleteObject(bitmap);
				continue;
			}
			HGDIOBJ old_bitmap = ::SelectObject(dc, bitmap);
			HFONT font_aliased = MakeFont(face.family, face.bold, face.italic, px, false);
			HFONT font_smooth = MakeFont(face.family, face.bold, face.italic, px, true);
			const size_t bytes = (size_t)cell_width * cell_height * 4;

			for (size_t i = 0; i < chars.size(); ++i) {
				std::vector<std::vector<unsigned int> > seen;
				std::vector<unsigned int> columns;
				int width = 0, height = 0;
				const int style_base = (int)face_index * 1000 + px * 10;

				// variant 0: aliased
				RenderChar(dc, font_aliased, chars[i].second, bits, bytes);
				if (ExtractGlyph((const unsigned char *)bits, cell_width, cell_height, kSmoothThreshold[0],
					&columns, &width, &height) && IsNewShape(&seen, width, height, columns)) {
					AddCandidate(chars[i].first, style_base + 0, width, height, columns);
				}
				// variants 1..3: anti-aliased, three thresholds
				RenderChar(dc, font_smooth, chars[i].second, bits, bytes);
				for (int variant = 1; variant < kVariantsPerSize; ++variant) {
					if (ExtractGlyph((const unsigned char *)bits, cell_width, cell_height, kSmoothThreshold[variant],
						&columns, &width, &height) && IsNewShape(&seen, width, height, columns)) {
						AddCandidate(chars[i].first, style_base + variant, width, height, columns);
					}
				}
			}

			::SelectObject(dc, ::GetStockObject(SYSTEM_FONT));
			::DeleteObject(font_aliased);
			::DeleteObject(font_smooth);
			::SelectObject(dc, old_bitmap);
			::DeleteObject(bitmap);
		}
	}
	::DeleteDC(dc);
	::ReleaseDC(NULL, screen);
}

void CFontSuggest::Vote(int group, int style_id) {
	if (style_id < 0) return;
	_votes_style[std::make_pair(group, style_id)]++;
	_votes_size[std::make_pair(group, style_id / 10)]++;
}

SFontMatch CFontSuggest::Match(const unsigned int *columns, int column_count, bool prefer_numeric, int group) {
	SFontMatch result;
	if (_faces.empty() || columns == NULL) return result;
	EnsureBuilt();
	if (_candidates.empty()) return result;

	// The unknown glyph, normalised like the candidates:
	// no empty columns at the edges, lowest pixel row = bit 0
	const int count = std::min(column_count, kMaxGlyphSide);
	int first = 0, last = count - 1;
	while (first <= last && columns[first] == 0) first++;
	while (last >= first && columns[last] == 0) last--;
	if (first > last) return result;
	unsigned int all_pixels = 0;
	for (int i = first; i <= last; ++i) all_pixels |= columns[i];
	if (all_pixels == 0) return result;
	int lowest = 0, highest = 31;
	while (((all_pixels >> lowest) & 1u) == 0) lowest++;
	while (((all_pixels >> highest) & 1u) == 0) highest--;
	const int glyph_width = last - first + 1;
	const int glyph_height = highest - lowest + 1;
	unsigned int glyph[kMaxGlyphSide + 1];
	for (int i = 0; i < glyph_width; ++i) glyph[i] = columns[first + i] >> lowest;

	double best_score[256];
	int best_style[256];
	for (int i = 0; i < 256; ++i) { best_score[i] = -1.0; best_style[i] = -1; }

	for (size_t k = 0; k < _candidates.size(); ++k) {
		const SCandidate &candidate = _candidates[k];
		if (abs((int)candidate.width - glyph_width) > 2 || abs((int)candidate.height - glyph_height) > 2) continue;
		const unsigned int *shape = &_pool[candidate.offset];
		double score = 0.0;
		for (int dx = -1; dx <= 1; ++dx) {
			for (int dy = -1; dy <= 1; ++dy) {
				const double value = Overlap(glyph, glyph_width, shape, candidate.width, dx, dy)
					- 0.01 * (abs(dx) + abs(dy));
				if (value > score) score = value;
			}
		}
		if (prefer_numeric && !IsNumericChar(candidate.ch)) score -= 0.06;
		// The style the user confirmed before in this font group
		std::map<std::pair<int, int>, int>::const_iterator exact = _votes_style.find(std::make_pair(group, candidate.style_id));
		std::map<std::pair<int, int>, int>::const_iterator loose = _votes_size.find(std::make_pair(group, candidate.style_id / 10));
		const double bonus = 0.015 * (exact != _votes_style.end() ? exact->second : 0)
			+ 0.010 * (loose != _votes_size.end() ? loose->second : 0);
		score += std::min(0.10, bonus);

		const int index = (unsigned char)candidate.ch;
		if (score > best_score[index]) {
			best_score[index] = score;
			best_style[index] = candidate.style_id;
		}
	}

	std::vector<std::pair<double, int> > ranking;		// (score, character), best first
	for (int i = 0; i < 256; ++i) {
		if (best_score[i] >= 0.0) ranking.push_back(std::make_pair(best_score[i], i));
	}
	if (ranking.empty()) return result;
	std::sort(ranking.begin(), ranking.end(), std::greater<std::pair<double, int> >());
	const int best = ranking[0].second;
	const int second = ranking.size() > 1 ? ranking[1].second : -1;
	for (size_t i = 0; i < ranking.size() && i < 6; ++i) {
		SFontChoice choice;
		choice.ch = (char)ranking[i].second;
		choice.score = std::min(1.0, ranking[i].first);
		choice.style_id = best_style[ranking[i].second];
		result.top.push_back(choice);
	}

	result.found = true;
	result.ch = (char)best;
	result.score = std::min(1.0, best_score[best]);
	result.style_id = best_style[best];
	if (second >= 0) {
		result.runner_up_ch = (char)second;
		result.runner_up = std::min(1.0, best_score[second]);
		const double margin = best_score[best] - best_score[second];
		result.ambiguous = margin < 0.02 || (margin < 0.08 && AreLookalikes((char)best, (char)second));
	}
	const int face_index = result.style_id / 1000;
	const int px = (result.style_id % 1000) / 10;
	if (face_index >= 0 && face_index < (int)_faces.size()) {
		char text[32];
		sprintf_s(text, sizeof(text), " %dpx", px);
		result.description = _faces[face_index].title + text;
	}
	return result;
}
