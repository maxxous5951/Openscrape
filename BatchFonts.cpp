//******************************************************************************
//
// This file is part of the OpenHoldem project
//    Source code:           https://github.com/OpenHoldem/openholdembot/
//    Forums:                http://www.maxinmontreal.com/forums/index.php
//    Licensed under GPL v3: http://www.gnu.org/licenses/gpl.html
//
//******************************************************************************
//
// Purpose: Batch completion of fonts, see BatchFonts.h
//
//******************************************************************************

#include "stdafx.h"
#include <afxdlgs.h>
#include <algorithm>
#include <math.h>
#include <memory>
#include <map>
#include <string>
#include <utility>
#include "BatchFonts.h"
#include "DialogTableMap.h"
#include "MainFrm.h"
#include "OpenScrape.h"
#include "OpenScrapeDoc.h"
#include "..\CTablemap\CTablemap.h"
#include "..\CTransform\CTransform.h"
#include "..\Shared\IniSettings\IniSettings.h"
#include "FontSuggest.h"

typedef std::pair<int, std::string> TGlyphKey;
typedef std::map<TGlyphKey, SBatchGlyph> TGlyphMap;

namespace {

// Text regions have a transform "T0" .. "T9" (the digit is the font group)
bool IsTextRegion(const CString &transform, int *group) {
	if (transform.GetLength() < 2) return false;
	if (transform.Left(1) != "T") return false;
	const char digit = transform.GetAt(transform.GetLength() - 1);
	if (digit < '0' || digit > '9') return false;
	*group = digit - '0';
	return *group < k_max_number_of_font_groups_in_tablemap;
}

// Kind of a text region, from its name (p0name, u1balance, p2bet, c0pot0, i3label ...)
int RegionCategory(const CString &region_name) {
	CString name = region_name;
	name.MakeLower();
	if (name.Left(1) == "i" && (name.Find("label") >= 0 || name.Find("edit") >= 0
		|| name.Find("button") >= 0)) return k_batch_cat_buttons;
	if (name.Find("name") >= 0)    return k_batch_cat_names;
	if (name.Find("balance") >= 0) return k_batch_cat_balances;
	if (name.Find("bet") >= 0)     return k_batch_cat_bets;
	if (name.Find("pot") >= 0)     return k_batch_cat_pots;
	return k_batch_cat_other;
}

// Kinds of regions to scan (bit mask), kept between two runs
unsigned g_batch_categories = (1u << k_batch_cat_count) - 1;

// Same separation of the characters as "Create Font" does for a single region,
// but the unknown characters are only collected, not asked for.
void CollectUnknownGlyphs(RMapCI region, const CString &file_name, int group, int width, int height,
	const std::shared_ptr<HBITMAP__> &region_image,
	const bool background[], const bool (*character)[MAX_CHAR_HEIGHT], CTransform *trans, TGlyphMap *found) {
	int scan_pos = 0;
	// skip initial background bands
	while (scan_pos < width && background[scan_pos]) scan_pos++;
	while (scan_pos < width) {
		const int start = scan_pos;
		// scan for the next background band
		while (scan_pos < width && !background[scan_pos]) scan_pos++;
		int x_begin = 0, x_end = 0, y_begin = 0, y_end = 0;
		trans->GetShiftLeftDownIndexes(start, scan_pos - start, height, background, character,
			&x_begin, &x_end, &y_begin, &y_end);
		STablemapFont glyph;
		CString spaced_hexmash;
		trans->CalcHexmash(x_begin, x_end, y_begin, y_end, character, &spaced_hexmash, true);
		int pos = 0, x_count = 0;
		CString number = spaced_hexmash.Tokenize(" ", pos);
		while (pos != -1 && x_count < MAX_SINGLE_CHAR_WIDTH) {
			glyph.x[x_count++] = strtoul(number.GetString(), NULL, 16);
			number = spaced_hexmash.Tokenize(" ", pos);
		}
		glyph.x_count = x_count;
		trans->CalcHexmash(x_begin, x_end, y_begin, y_end, character, &glyph.hexmash, false);
		glyph.ch = '?';
		// skip background bands
		while (scan_pos < width && background[scan_pos]) scan_pos++;

		if (glyph.x_count <= 0 || glyph.hexmash.IsEmpty()) continue;
		// Only characters that are not yet part of the font
		if (p_tablemap->t$(group)->find(glyph.hexmash) != p_tablemap->t$(group)->end()) continue;

		const TGlyphKey key(group, std::string((LPCSTR)glyph.hexmash));
		TGlyphMap::iterator it = found->find(key);
		if (it != found->end()) {
			it->second.occurrences++;
		} else {
			SBatchGlyph entry;
			entry.group = group;
			entry.font = glyph;
			entry.occurrences = 1;
			entry.example_file = file_name;
			entry.example_region = region->first;
			entry.assigned = false;
			entry.skipped = false;
			entry.previous_ch = 0;
			entry.image = region_image;
			entry.image_width = width;
			entry.image_height = height;
			entry.box.left = x_begin;
			entry.box.top = y_begin;
			entry.box.right = x_end;
			entry.box.bottom = y_end;
			found->insert(std::make_pair(key, entry));
		}
	}
}

// Returns false if the image can't be read
bool ScanImage(const CString &path, const CString &file_name, TGlyphMap *found, int *skipped_regions) {
	HBITMAP bitmap = (HBITMAP)LoadImage(NULL, path.GetString(), IMAGE_BITMAP, 0, 0,
		LR_LOADFROMFILE | LR_CREATEDIBSECTION);
	if (bitmap == NULL) return false;
	BITMAP info;
	ZeroMemory(&info, sizeof(info));
	GetObject(bitmap, sizeof(info), &info);

	HDC hdc_screen = CreateDC("DISPLAY", NULL, NULL, NULL);
	HDC hdc = CreateCompatibleDC(hdc_screen);
	HDC hdc_region = CreateCompatibleDC(hdc_screen);
	HGDIOBJ old_bitmap = SelectObject(hdc, bitmap);
	CTransform trans;

	for (RMapCI region = p_tablemap->r$()->begin(); region != p_tablemap->r$()->end(); ++region) {
		int group = 0;
		if (!IsTextRegion(region->second.transform, &group)) continue;
		if (!(g_batch_categories & (1u << RegionCategory(region->first)))) continue;
		const int width = region->second.right - region->second.left + 1;
		const int height = region->second.bottom - region->second.top + 1;
		// Regions that don't fit into the image or into our buffers are ignored
		if (width <= 0 || height <= 0 || width > MAX_CHAR_WIDTH || height > MAX_CHAR_HEIGHT
			|| region->second.left < 0 || region->second.top < 0
			|| region->second.right >= info.bmWidth || region->second.bottom >= info.bmHeight) {
			(*skipped_regions)++;
			continue;
		}
		// The bitmap lives as long as one of the glyphs found in it needs it
		std::shared_ptr<HBITMAP__> bitmap_region(CreateCompatibleBitmap(hdc_screen, width, height),
			[](HBITMAP__ *handle) { if (handle != NULL) DeleteObject(handle); });
		if (!bitmap_region) continue;
		HGDIOBJ old_region_bitmap = SelectObject(hdc_region, bitmap_region.get());
		BitBlt(hdc_region, 0, 0, width, height, hdc, region->second.left, region->second.top, SRCCOPY);

		bool background[MAX_CHAR_WIDTH];
		for (int i = 0; i < MAX_CHAR_WIDTH; i++) background[i] = true;
		bool character[MAX_CHAR_WIDTH][MAX_CHAR_HEIGHT] = { false };
		CString text = "", separation = "";
		trans.TTypeTransform(region, hdc_region, &text, &separation, background, character);

		SelectObject(hdc_region, old_region_bitmap);	// deselect, the bitmap stays alive

		CollectUnknownGlyphs(region, file_name, group, width, height, bitmap_region,
			background, character, &trans, found);
	}

	SelectObject(hdc, old_bitmap);
	DeleteDC(hdc_region);
	DeleteDC(hdc);
	DeleteDC(hdc_screen);
	DeleteObject(bitmap);
	return true;
}

// ---------------------------------------------------------------------------
// OCR suggestion
// ---------------------------------------------------------------------------

// Remembered while OpenScrape is running
bool g_ocr_enabled = false;
int g_ocr_preset = 0;
int g_ocr_threshold = 100;
int g_ocr_min_confidence = 70;

tesseract::TessBaseAPI *g_ocr_api = NULL;
bool g_ocr_init_failed = false;

bool InitOcr() {
	if (g_ocr_api != NULL) return true;
	if (g_ocr_init_failed) return false;
	tesseract::TessBaseAPI *api_new = new tesseract::TessBaseAPI();
	if (api_new->Init("tessdata", "eng") == -1) {		// same as the AutoOcr transforms
		delete api_new;
		g_ocr_init_failed = true;
		AfxMessageBox("OCR: failed to load the tessdata files.\nMake sure the tessdata folder is present.", MB_ICONWARNING);
		return false;
	}
	api_new->SetPageSegMode(tesseract::PSM_SINGLE_LINE);
	g_ocr_api = api_new;
	return true;
}

// Numbers only for balance, bet and pot regions: far fewer confusions (0/O, 1/l, 5/S)
std::string WhitelistForRegion(const CString &region_name) {
	CString name = region_name;
	name.MakeLower();
	if (name.Find("balance") >= 0 || name.Find("bet") >= 0 || name.Find("pot") >= 0) {
		return "0123456789.,$\xE2\x82\xAC\xC2\xA3";		// digits . , $ euro pound (UTF-8)
	}
	return "";
}

bool BitmapToGray(HBITMAP bitmap, int width, int height, cv::Mat *gray) {
	BITMAPINFO info;
	ZeroMemory(&info, sizeof(info));
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height;			// top-down
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	cv::Mat bgra(height, width, CV_8UC4);
	HDC hdc = GetDC(NULL);
	const int lines = GetDIBits(hdc, bitmap, 0, height, bgra.data, &info, DIB_RGB_COLORS);
	ReleaseDC(NULL, hdc);
	if (lines != height) return false;
	cv::cvtColor(bgra, *gray, cv::COLOR_BGRA2GRAY);
	return true;
}

// One pass: enlarge, binarize (like the AutoOcr transforms), read with Tesseract
bool OcrPass(const cv::Mat &gray, int binary_threshold, const std::string &whitelist,
	SBatchOcrResult *result, double *mean_confidence) {
	const int kBorder = 12;
	const double scale = std::max(1.0, std::min(8.0, 56.0 / gray.rows));
	cv::Mat big, bin, framed;
	cv::resize(gray, big, cv::Size(), scale, scale, cv::INTER_CUBIC);
	cv::threshold(big, bin, binary_threshold, 255, cv::THRESH_BINARY_INV);	// bright text -> black
	if (cv::mean(bin)[0] < 127.0) cv::bitwise_not(bin, bin);					// dark text on light: keep black on white
	cv::copyMakeBorder(bin, framed, kBorder, kBorder, kBorder, kBorder, cv::BORDER_CONSTANT, cv::Scalar(255));

	g_ocr_api->SetVariable("tessedit_char_whitelist", whitelist.c_str());
	g_ocr_api->SetImage(framed.data, framed.cols, framed.rows, 1, (int)framed.step);
	g_ocr_api->Recognize(0);

	result->symbols.clear();
	double sum = 0;
	tesseract::ResultIterator *iterator = g_ocr_api->GetIterator();
	if (iterator != NULL) {
		const tesseract::PageIteratorLevel level = tesseract::RIL_SYMBOL;
		do {
			char *text = iterator->GetUTF8Text(level);
			if (text != NULL) {
				int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
				iterator->BoundingBox(level, &x1, &y1, &x2, &y2);
				SBatchOcrSymbol symbol;
				symbol.text = text;
				symbol.confidence = iterator->Confidence(level);
				symbol.left = (x1 - kBorder) / scale;
				symbol.right = (x2 - kBorder) / scale;
				if (!symbol.text.empty() && symbol.text != " " && symbol.text != "\n") {
					result->symbols.push_back(symbol);
					sum += symbol.confidence;
				}
				delete[] text;
			}
		} while (iterator->Next(level));
		delete iterator;
	}
	g_ocr_api->Clear();
	result->ok = !result->symbols.empty();
	*mean_confidence = result->ok ? sum / result->symbols.size() : 0.0;
	return result->ok;
}

// The two presets are the ones of the AutoOcr0 / AutoOcr1 transforms:
// AutoOcr0 = thresholds 100 and T, AutoOcr1 = T and 76 (T = threshold of the user).
// The pass with the better confidence wins.
SBatchOcrResult ReadRegionWithOcr(HBITMAP bitmap, int width, int height, int preset, int user_threshold,
	const std::string &whitelist) {
	SBatchOcrResult best;
	best.ok = false;
	if (!InitOcr()) return best;
	cv::Mat gray;
	if (!BitmapToGray(bitmap, width, height, &gray)) return best;
	int thresholds[2] = { preset == 0 ? 100 : user_threshold, preset == 0 ? user_threshold : 76 };
	double best_confidence = -1.0;
	for (int pass = 0; pass < 2; ++pass) {
		if (pass == 1 && thresholds[1] == thresholds[0]) break;
		SBatchOcrResult current;
		double confidence = 0.0;
		if (OcrPass(gray, thresholds[pass], whitelist, &current, &confidence) && confidence > best_confidence) {
			best = current;
			best_confidence = confidence;
		}
	}
	return best;
}

// UTF-8 -> ANSI, only if it is one single character that exists in the code page
bool Utf8ToAnsiChar(const std::string &utf8, char *ch) {
	if (utf8.empty()) return false;
	wchar_t wide[8];
	const int wide_length = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), wide, 8);
	if (wide_length != 1) return false;
	char ansi[4];
	BOOL used_default = FALSE;
	const int length = WideCharToMultiByte(CP_ACP, 0, wide, 1, ansi, 4, "?", &used_default);
	if (length != 1 || used_default) return false;
	*ch = ansi[0];
	return true;
}

struct SOcrSuggestion {
	bool	has_char;		// one character for this glyph
	char	ch;
	float	confidence;
	int		cut;			// 0 = none, otherwise suggested number of columns left of the cut
	CString	info;
};

// Which of the characters read by the OCR sit at the place of this glyph?
SOcrSuggestion MakeSuggestion(const SBatchOcrResult &result, const SBatchGlyph &glyph) {
	SOcrSuggestion suggestion;
	suggestion.has_char = false;
	suggestion.ch = 0;
	suggestion.confidence = 0;
	suggestion.cut = 0;
	if (!result.ok) {
		suggestion.info = "OCR: nothing read in this region";
		return suggestion;
	}
	const double glyph_left = glyph.box.left;
	const double glyph_right = glyph.box.right + 1.0;		// exclusive
	const double glyph_width = std::max(1.0, glyph_right - glyph_left);
	std::vector<const SBatchOcrSymbol *> hits;
	for (size_t i = 0; i < result.symbols.size(); ++i) {
		const SBatchOcrSymbol &symbol = result.symbols[i];
		const double overlap = std::min(glyph_right, symbol.right) - std::max(glyph_left, symbol.left);
		const double symbol_width = std::max(1.0, symbol.right - symbol.left);
		if (overlap >= 0.35 * glyph_width || overlap >= 0.6 * symbol_width) hits.push_back(&symbol);
	}
	if (hits.empty()) {
		suggestion.info = "OCR: nothing read at this place";
		return suggestion;
	}
	const SBatchOcrSymbol &first = *hits[0];
	suggestion.has_char = Utf8ToAnsiChar(first.text, &suggestion.ch);
	suggestion.confidence = first.confidence;
	if (hits.size() >= 2) {
		// Several characters in one glyph: they are glued together. Cut between the first two.
		const SBatchOcrSymbol &second = *hits[1];
		const double boundary = (std::min(first.right, second.right) + std::max(first.left, second.left)) / 2.0;
		const int columns = std::min(glyph.font.x_count, (int)MAX_SINGLE_CHAR_WIDTH);
		suggestion.cut = std::max(1, std::min(columns - 1, (int)floor(boundary - glyph_left + 0.5)));
		CString all;
		for (size_t i = 0; i < hits.size(); ++i) {
			all.AppendFormat("%s'%s'", i > 0 ? " + " : "", hits[i]->text.c_str());
		}
		suggestion.info.Format("OCR: %s - glued? Cut suggested, press Down", all.GetString());
		suggestion.has_char = false;	// the character is for the left part, after the split
	} else {
		suggestion.info.Format("OCR: '%s'  (%d %%)", first.text.c_str(), (int)(first.confidence + 0.5f));
	}
	return suggestion;
}

bool MoreFrequent(const SBatchGlyph &a, const SBatchGlyph &b) {
	if (a.occurrences != b.occurrences) return a.occurrences > b.occurrences;
	if (a.group != b.group) return a.group < b.group;
	return a.font.hexmash < b.font.hexmash;
}

// ---------------------------------------------------------------------------
// Variants of the same character
//
// A client draws the same character a bit differently depending on its sub-pixel
// position / anti-aliasing, so the same "6" shows up as several shapes that differ
// by one or two pixels. They are grouped, so that the character is typed only once.
// ---------------------------------------------------------------------------

const double kSimilarGlyphPercent = 6.0;		// max. differing pixels in % of the lit pixels

int LitPixels(unsigned int v) {
	int n = 0;
	while (v) { v &= v - 1; ++n; }
	return n;
}

// Same measure as the fuzzy font scan of OpenHoldem: differing pixels, compared to
// the lit pixels of the reference shape (missing columns count as empty).
bool IsSimilarGlyph(const STablemapFont &reference, const STablemapFont &other, double max_percent) {
	if (abs(reference.x_count - other.x_count) > 1) return false;
	const int columns = std::min(std::max(reference.x_count, other.x_count), (int)MAX_SINGLE_CHAR_WIDTH);
	int different = 0, lit = 0;
	for (int j = 0; j < columns; ++j) {
		const unsigned int a = (j < reference.x_count) ? reference.x[j] : 0u;
		const unsigned int b = (j < other.x_count) ? other.x[j] : 0u;
		different += LitPixels(a ^ b);
		lit += LitPixels(a);
	}
	if (lit <= 0) return false;
	// small glyphs ('.', 'i', ...) may differ by one pixel when they are big enough to be safe
	const double allowed = std::max(max_percent / 100.0 * lit, lit >= 12 ? 1.0 : 0.0);
	return different <= allowed;
}

// The glyphs come sorted by frequency: the most frequent one of a family stays in the
// list, the others become its variants. A shape that is close to two different
// representatives is not grouped (it could belong to either). Returns how many shapes
// were grouped; the list is sorted again afterwards.
int GroupSimilarGlyphs(std::vector<SBatchGlyph> *glyphs, double max_percent) {
	std::vector<SBatchGlyph> representatives;
	int grouped = 0;
	for (size_t i = 0; i < glyphs->size(); ++i) {
		const SBatchGlyph &glyph = (*glyphs)[i];
		int match = -1, matches = 0;
		for (size_t r = 0; r < representatives.size(); ++r) {
			if (representatives[r].group != glyph.group) continue;
			if (!IsSimilarGlyph(representatives[r].font, glyph.font, max_percent)) continue;
			if (match < 0) match = (int)r;
			matches++;
		}
		if (matches == 1) {
			representatives[match].occurrences += glyph.occurrences;
			representatives[match].variants.push_back(glyph.font);
			grouped++;
		} else {
			representatives.push_back(glyph);
		}
	}
	*glyphs = representatives;
	std::stable_sort(glyphs->begin(), glyphs->end(), MoreFrequent);
	return grouped;
}

// One part of a glyph that consists of several touching characters:
// the columns first..last (inclusive) of "whole", with the same rules as the
// text recognition uses (no empty columns at the edges, lowest pixel row = bit 0).
bool MakeGlyphPart(const SBatchGlyph &whole, int first, int last, SBatchGlyph *part) {
	const int count = std::min(whole.font.x_count, (int)MAX_SINGLE_CHAR_WIDTH);
	first = std::max(first, 0);
	last = std::min(last, count - 1);
	while (first <= last && whole.font.x[first] == 0) first++;
	while (last >= first && whole.font.x[last] == 0) last--;
	if (first > last) return false;

	unsigned int all_pixels = 0;
	for (int i = first; i <= last; ++i) all_pixels |= whole.font.x[i];
	if (all_pixels == 0) return false;
	int lowest = 0, highest = 31;
	while (((all_pixels >> lowest) & 1u) == 0) lowest++;
	while (((all_pixels >> highest) & 1u) == 0) highest--;

	*part = whole;
	part->variants.clear();
	part->font.x_count = last - first + 1;
	part->font.hexmash = "";
	for (int i = first; i <= last; ++i) {
		const unsigned int value = whole.font.x[i] >> lowest;	// bottom of this part = bit 0
		part->font.x[i - first] = value;
		CString hex;
		hex.Format("%x", value);
		part->font.hexmash += hex;
	}
	part->font.ch = '?';
	part->assigned = false;
	part->skipped = false;
	part->previous_ch = 0;
	// Position inside the region (bit b is the row box.bottom - b)
	part->box.left = whole.box.left + first;
	part->box.right = whole.box.left + last;
	part->box.top = whole.box.bottom - highest;
	part->box.bottom = whole.box.bottom - lowest;
	return true;
}

// ---------------------------------------------------------------------------
// Suggestion from font files: settings (ini-file of OpenScrape, section BatchFonts)
// ---------------------------------------------------------------------------

bool g_ttf_enabled = false;
int g_ttf_min_score = 85;
bool g_ttf_settings_loaded = false;

std::string BatchIniFile() {
	return OpenHoldemIni::IniFilePath("OpenScrape");
}

// Once per run of OpenScrape: the list of font files is remembered between runs
void LoadTtfSettings() {
	if (g_ttf_settings_loaded) return;
	g_ttf_settings_loaded = true;
	const std::string file = BatchIniFile();
	g_ttf_enabled = OpenHoldemIni::ReadInt(file, "BatchFonts", "ttf_enabled", 0) != 0;
	g_ttf_min_score = std::max(0, std::min(100, OpenHoldemIni::ReadInt(file, "BatchFonts", "ttf_min_score", 85)));
	const int count = std::max(0, std::min(64, OpenHoldemIni::ReadInt(file, "BatchFonts", "ttf_count", 0)));
	std::vector<std::string> paths;
	for (int i = 0; i < count; ++i) {
		char key[32];
		sprintf_s(key, sizeof(key), "ttf_%d", i);
		const std::string path = OpenHoldemIni::ReadString(file, "BatchFonts", key, "");
		if (!path.empty()) paths.push_back(path);
	}
	if (!paths.empty()) FontSuggest().LoadFiles(paths, NULL);
}

void SaveTtfSettings() {
	const std::string file = BatchIniFile();
	OpenHoldemIni::WriteInt(file, "BatchFonts", "ttf_enabled", g_ttf_enabled ? 1 : 0);
	OpenHoldemIni::WriteInt(file, "BatchFonts", "ttf_min_score", g_ttf_min_score);
	const std::vector<std::string> &paths = FontSuggest().RequestedFiles();
	OpenHoldemIni::WriteInt(file, "BatchFonts", "ttf_count", (int)paths.size());
	for (size_t i = 0; i < paths.size(); ++i) {
		char key[32];
		sprintf_s(key, sizeof(key), "ttf_%d", (int)i);
		OpenHoldemIni::WriteString(file, "BatchFonts", key, paths[i].c_str());
	}
}

}  // namespace

int CBatchFonts::ScanFolder(const CString &folder, std::vector<SBatchGlyph> *glyphs,
	int *unreadable_files, int *skipped_regions) {
	TGlyphMap found;
	int images = 0;
	*unreadable_files = 0;
	*skipped_regions = 0;

	CString base = folder;
	if (!base.IsEmpty() && base.Right(1) != "\\") base += "\\";
	WIN32_FIND_DATA find_data;
	HANDLE handle = FindFirstFile(base + "*.bmp", &find_data);
	if (handle != INVALID_HANDLE_VALUE) {
		do {
			if (find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
			if (ScanImage(base + find_data.cFileName, find_data.cFileName, &found, skipped_regions)) {
				images++;
			} else {
				(*unreadable_files)++;
			}
		} while (FindNextFile(handle, &find_data));
		FindClose(handle);
	}

	glyphs->clear();
	for (TGlyphMap::const_iterator it = found.begin(); it != found.end(); ++it) {
		glyphs->push_back(it->second);
	}
	std::stable_sort(glyphs->begin(), glyphs->end(), MoreFrequent);
	return images;
}

void CBatchFonts::Run(CWnd *parent) {
	COpenScrapeDoc *doc = COpenScrapeDoc::GetDocument();
	if (p_tablemap->r$()->empty()) {
		AfxMessageBox("Please load or create a tablemap with text regions first.", MB_ICONINFORMATION);
		return;
	}
	CFolderPickerDialog folder_dialog(NULL, 0, parent, 0);
	folder_dialog.m_ofn.lpstrTitle = "Folder with the bmp files (e.g. replay frames)";
	if (folder_dialog.DoModal() != IDOK) return;

	// Which kinds of regions?
	CDlgBatchFilter filter_dialog(parent);
	for (RMapCI region = p_tablemap->r$()->begin(); region != p_tablemap->r$()->end(); ++region) {
		int group = 0;
		if (IsTextRegion(region->second.transform, &group)) {
			filter_dialog.counts[RegionCategory(region->first)]++;
		}
	}
	filter_dialog.mask = g_batch_categories;
	if (filter_dialog.DoModal() != IDOK) return;
	g_batch_categories = filter_dialog.mask;

	std::vector<SBatchGlyph> glyphs;
	int unreadable = 0, skipped_regions = 0, images = 0;
	{
		CWaitCursor wait;
		images = ScanFolder(folder_dialog.GetPathName(), &glyphs, &unreadable, &skipped_regions);
	}
	CString summary;
	summary.Format("%d image(s) scanned, %d unknown character shape(s) found.", images, (int)glyphs.size());
	if (unreadable > 0) summary.AppendFormat("\n%d file(s) could not be read.", unreadable);
	if (skipped_regions > 0) summary.AppendFormat("\n%d region(s) ignored (outside the image or too large).", skipped_regions);
	if (glyphs.empty()) {
		AfxMessageBox(summary, MB_ICONINFORMATION);
		return;
	}

	// Variants of the same character (differences of a pixel or two)
	bool keep_variants = true;
	{
		std::vector<SBatchGlyph> grouped_glyphs = glyphs;
		const int grouped = GroupSimilarGlyphs(&grouped_glyphs, kSimilarGlyphPercent);
		if (grouped > 0) {
			CString question;
			question.Format("%d of the %d shapes differ from a more frequent shape by only a few pixels "
				"(anti-aliasing, sub-pixel position): they are variants of the same character.\n\n"
				"Yes: group them - you type %d character(s) instead of %d.\n"
				"No: show every shape on its own.",
				grouped, (int)glyphs.size(), (int)grouped_glyphs.size(), (int)glyphs.size());
			const int answer = AfxMessageBox(question, MB_YESNOCANCEL | MB_ICONQUESTION);
			if (answer == IDCANCEL) return;
			if (answer == IDYES) {
				glyphs = grouped_glyphs;
				const int keep = AfxMessageBox("Add all the variants to the fonts?\n\n"
					"Yes: all of them (every variant is recognised exactly - the normal way).\n"
					"No: only the most frequent shape of each group (only for fuzzy fonts: "
					"set the symbol t<group>type of the tablemap to \"fuzzy\").",
					MB_YESNOCANCEL | MB_ICONQUESTION);
				if (keep == IDCANCEL) return;
				keep_variants = (keep == IDYES);
			}
		}
	}

	CDlgBatchFonts dialog(parent);
	dialog.glyphs = glyphs;
	dialog.image_count = images;
	if (dialog.DoModal() != IDOK) return;

	int added = 0, added_variants = 0;
	for (size_t i = 0; i < dialog.glyphs.size(); ++i) {
		const SBatchGlyph &glyph = dialog.glyphs[i];
		if (!glyph.assigned) continue;
		if (p_tablemap->t$_insert(glyph.group, glyph.font)) added++;
		if (!keep_variants) continue;
		for (size_t v = 0; v < glyph.variants.size(); ++v) {
			STablemapFont variant = glyph.variants[v];
			variant.ch = glyph.font.ch;
			if (p_tablemap->t$_insert(glyph.group, variant)) {
				added++;
				added_variants++;
			}
		}
	}
	if (added > 0) {
		theApp.m_TableMapDlg->update_tree("Fonts");
		theApp.m_TableMapDlg->update_display();
		theApp.m_TableMapDlg->Invalidate(false);
		doc->SetModifiedFlag(true);
	}
	CString result;
	result.Format("%d character(s) added to the fonts.", added);
	if (added_variants > 0) result.AppendFormat("\n(%d of them are variants of another shape.)", added_variants);
	AfxMessageBox(result, MB_ICONINFORMATION);
}

// ---------------------------------------------------------------------------
// Dialog
// ---------------------------------------------------------------------------

IMPLEMENT_DYNAMIC(CDlgBatchFonts, CDialog)

CDlgBatchFonts::CDlgBatchFonts(CWnd *parent)
	: CDialog(CDlgBatchFonts::IDD, parent), image_count(0), _current(0), _cut(0),
	_ocr_enabled(false), _ocr_preset(0), _ocr_threshold(100), _ocr_min_confidence(70),
	_ttf_enabled(false), _ttf_min_score(85), _ttf_last_valid(false), _ttf_last_glyph(-1) {
}

CDlgBatchFonts::~CDlgBatchFonts() {
}

void CDlgBatchFonts::DoDataExchange(CDataExchange *pDX) {
	CDialog::DoDataExchange(pDX);
	DDX_Control(pDX, IDC_BATCH_CHAR, _character);
	DDX_Control(pDX, IDC_BATCH_PIXELS, _pixels);
	DDX_Control(pDX, IDC_BATCH_INFO, _info);
	DDX_Control(pDX, IDC_BATCH_PROGRESS, _progress);
}

BEGIN_MESSAGE_MAP(CDlgBatchFonts, CDialog)
	ON_WM_DRAWITEM()
	ON_BN_CLICKED(IDC_BATCH_SKIP, &CDlgBatchFonts::OnBnClickedSkip)
	ON_BN_CLICKED(IDC_BATCH_BACK, &CDlgBatchFonts::OnBnClickedBack)
	ON_BN_CLICKED(IDC_BATCH_FINISH, &CDlgBatchFonts::OnBnClickedFinish)
	ON_BN_CLICKED(IDC_BATCH_SPLIT, &CDlgBatchFonts::OnBnClickedSplit)
	ON_BN_CLICKED(IDC_BATCH_OCR_ENABLE, &CDlgBatchFonts::OnBnClickedOcrEnable)
	ON_CBN_SELCHANGE(IDC_BATCH_OCR_PRESET, &CDlgBatchFonts::OnCbnSelchangeOcrPreset)
	ON_EN_KILLFOCUS(IDC_BATCH_OCR_THRESHOLD, &CDlgBatchFonts::OnEnKillfocusOcrOption)
	ON_EN_KILLFOCUS(IDC_BATCH_OCR_MINCONF, &CDlgBatchFonts::OnEnKillfocusOcrOption)
	ON_BN_CLICKED(IDC_BATCH_TTF_ENABLE, &CDlgBatchFonts::OnBnClickedTtfEnable)
	ON_BN_CLICKED(IDC_BATCH_TTF_FILES, &CDlgBatchFonts::OnBnClickedTtfFiles)
	ON_EN_KILLFOCUS(IDC_BATCH_TTF_MINSCORE, &CDlgBatchFonts::OnEnKillfocusTtfOption)
END_MESSAGE_MAP()

int CDlgBatchFonts::AssignedCount() const {
	int count = 0;
	for (size_t i = 0; i < glyphs.size(); ++i) if (glyphs[i].assigned) count++;
	return count;
}

BOOL CDlgBatchFonts::OnInitDialog() {
	CDialog::OnInitDialog();
	LOGFONT lf;
	ZeroMemory(&lf, sizeof(lf));
	lf.lfHeight = 8;
	lf.lfQuality = PROOF_QUALITY;
	strcpy_s(lf.lfFaceName, 32, "Courier New");
	_fixed_font.CreateFontIndirect(&lf);
	_pixels.SetFont(&_fixed_font);
	_character.SetLimitText(1);
	SetDlgItemText(IDC_BATCH_HINT, "Characters glued together?\r\nLeft/Right = cut, Down = split");
	// OCR options (remembered between two runs)
	CComboBox *preset = (CComboBox *)GetDlgItem(IDC_BATCH_OCR_PRESET);
	preset->AddString("AutoOcr0");
	preset->AddString("AutoOcr1");
	preset->SetCurSel(g_ocr_preset);
	CheckDlgButton(IDC_BATCH_OCR_ENABLE, g_ocr_enabled ? BST_CHECKED : BST_UNCHECKED);
	SetDlgItemInt(IDC_BATCH_OCR_THRESHOLD, g_ocr_threshold, FALSE);
	SetDlgItemInt(IDC_BATCH_OCR_MINCONF, g_ocr_min_confidence, FALSE);
	ReadOcrOptions();
	// Font suggestion options (the font files are remembered between runs)
	LoadTtfSettings();
	CheckDlgButton(IDC_BATCH_TTF_ENABLE, (g_ttf_enabled && FontSuggest().FontCount() > 0) ? BST_CHECKED : BST_UNCHECKED);
	SetDlgItemInt(IDC_BATCH_TTF_MINSCORE, g_ttf_min_score, FALSE);
	UpdateTtfInfo();
	ReadTtfOptions();
	_current = 0;
	ShowGlyph();
	return FALSE;	// we set the focus ourselves
}

void CDlgBatchFonts::ShowGlyph(bool only_redraw) {
	if (_current < 0 || _current >= (int)glyphs.size()) return;
	const SBatchGlyph &glyph = glyphs[_current];
	if (!only_redraw) _cut = 0;
	const int columns = std::min(glyph.font.x_count, (int)MAX_SINGLE_CHAR_WIDTH);

	CString text, variant_text;
	if (!glyph.variants.empty()) variant_text.Format("  (+%d similar variant(s) grouped)", (int)glyph.variants.size());
	text.Format("Character %d of %d  -  font group t%d  -  seen %d time(s)%s\r\nExample: %s, region %s",
		_current + 1, (int)glyphs.size(), glyph.group, glyph.occurrences, variant_text.GetString(),
		glyph.example_file.GetString(), glyph.example_region.GetString());
	_info.SetWindowText(text);

	int skipped = 0;
	for (size_t i = 0; i < glyphs.size(); ++i) if (glyphs[i].skipped) skipped++;
	text.Format("Typed: %d   Skipped: %d   Remaining: %d   (%d images scanned)",
		AssignedCount(), skipped, (int)glyphs.size() - AssignedCount() - skipped, image_count);
	_progress.SetWindowText(text);

	// The pixels, same style as in the font editor: highest set pixel first.
	// A "|" shows where the glyph would be cut in two.
	bool pixel[MAX_SINGLE_CHAR_WIDTH][32] = { false };
	int top = -1;
	for (int x = 0; x < columns; ++x) {
		for (int bit = 0; bit < 32; ++bit) {
			pixel[x][bit] = (glyph.font.x[x] & (1u << bit)) != 0;
			if (pixel[x][bit] && bit > top) top = bit;
		}
	}
	CString grid;
	for (int bit = top; bit >= 0; --bit) {
		for (int x = 0; x < columns; ++x) {
			if (_cut > 0 && x == _cut) grid.Append("|");
			grid.Append(pixel[x][bit] ? "X" : " ");
		}
		grid.Append("\r\n");
	}
	_pixels.SetWindowText(grid);

	GetDlgItem(IDC_BATCH_BACK)->EnableWindow(_current > 0);
	GetDlgItem(IDC_BATCH_SPLIT)->EnableWindow(columns >= 2);
	GetDlgItem(IDC_BATCH_IMAGE)->Invalidate();
	_character.SetFocus();		// so that the arrow keys and Space keep working
	if (only_redraw) return;

	SetDlgItemText(IDC_BATCH_TTF_RESULT, "");
	// Prefill when coming back to an already typed character
	CString typed = "";
	if (glyph.assigned) typed.Format("%c", glyph.font.ch);
	else if (glyph.previous_ch != 0) typed.Format("%c", glyph.previous_ch);
	_character.SetWindowText(typed);
	_character.SetSel(0, -1);
	if (!glyph.assigned && glyph.previous_ch != 0) {
		// Coming back after a mistake: the old character is erased, the user redoes it
		CString erased;
		erased.Format("Erased '%c' - press Enter to keep it, or type the right character", glyph.previous_ch);
		SetDlgItemText(IDC_BATCH_OCR_RESULT, erased);
		return;
	}
	if (SuggestAll()) ShowGlyph(true);		// a cut was suggested: show it
}

// Touching characters come as one single glyph. Left/Right move the cut,
// Down (or the Split button) cuts it into two glyphs.
void CDlgBatchFonts::MoveCut(int delta) {
	if (_current < 0 || _current >= (int)glyphs.size()) return;
	const int columns = std::min(glyphs[_current].font.x_count, (int)MAX_SINGLE_CHAR_WIDTH);
	if (columns < 2) return;
	if (_cut == 0) _cut = columns / 2;		// first press: start in the middle
	else _cut += delta;
	_cut = std::max(1, std::min(columns - 1, _cut));
	ShowGlyph(true);
}

void CDlgBatchFonts::SplitAtCut() {
	if (_current < 0 || _current >= (int)glyphs.size()) return;
	const SBatchGlyph whole = glyphs[_current];
	const int columns = std::min(whole.font.x_count, (int)MAX_SINGLE_CHAR_WIDTH);
	if (columns < 2) return;
	if (_cut == 0) {		// show where it would be cut first
		MoveCut(0);
		return;
	}
	// A character typed before the cut is meant for the left part: keep it
	CString typed;
	_character.GetWindowText(typed);
	SBatchGlyph parts[2];
	bool have_part[2];
	have_part[0] = MakeGlyphPart(whole, 0, _cut - 1, &parts[0]);
	have_part[1] = MakeGlyphPart(whole, _cut, columns - 1, &parts[1]);
	if (!have_part[0] && !have_part[1]) {
		MessageBox("Nothing to split here.", "Batch fonts", MB_OK | MB_ICONINFORMATION);
		return;
	}

	// The glyph is replaced by its parts. A part that is already in the font
	// is dropped, a part that is already in the list only adds its occurrences.
	glyphs.erase(glyphs.begin() + _current);
	int insert_at = _current;
	for (int i = 0; i < 2; ++i) {
		if (!have_part[i]) continue;
		SBatchGlyph &part = parts[i];
		if (p_tablemap->t$(part.group)->find(part.font.hexmash) != p_tablemap->t$(part.group)->end()) continue;
		bool merged = false;
		for (size_t j = 0; j < glyphs.size(); ++j) {
			if (glyphs[j].group == part.group && glyphs[j].font.hexmash == part.font.hexmash) {
				glyphs[j].occurrences += part.occurrences;
				merged = true;
				break;
			}
		}
		if (!merged) glyphs.insert(glyphs.begin() + insert_at++, part);
	}

	if (glyphs.empty()) {
		MessageBox("No unknown characters left.", "Batch fonts", MB_OK | MB_ICONINFORMATION);
		EndDialog(IDCANCEL);
		return;
	}
	_current = std::min(_current, (int)glyphs.size() - 1);
	ShowGlyph();
	if (typed.GetLength() == 1 && have_part[0]) {
		_character.SetWindowText(typed);
		_character.SetSel(0, -1);
	}
}

void CDlgBatchFonts::ReadOcrOptions() {
	_ocr_enabled = IsDlgButtonChecked(IDC_BATCH_OCR_ENABLE) == BST_CHECKED;
	_ocr_preset = std::max(0, ((CComboBox *)GetDlgItem(IDC_BATCH_OCR_PRESET))->GetCurSel());
	_ocr_threshold = std::max(1, std::min(254, (int)GetDlgItemInt(IDC_BATCH_OCR_THRESHOLD, NULL, FALSE)));
	_ocr_min_confidence = std::max(0, std::min(100, (int)GetDlgItemInt(IDC_BATCH_OCR_MINCONF, NULL, FALSE)));
	g_ocr_enabled = _ocr_enabled;
	g_ocr_preset = _ocr_preset;
	g_ocr_threshold = _ocr_threshold;
	g_ocr_min_confidence = _ocr_min_confidence;
}

// Reads the region of the current glyph (once per region image) and, if the OCR
// is on, prefills the character. It never accepts anything by itself.
bool CDlgBatchFonts::SuggestFromOcr(bool font_prefilled) {
	SetDlgItemText(IDC_BATCH_OCR_RESULT, "");
	if (!_ocr_enabled || _current < 0 || _current >= (int)glyphs.size()) return false;
	const SBatchGlyph &glyph = glyphs[_current];
	if (glyph.assigned || !glyph.image) return false;

	HBITMAP__ *key = glyph.image.get();
	std::map<HBITMAP__ *, SBatchOcrResult>::iterator found = _ocr_cache.find(key);
	if (found == _ocr_cache.end()) {
		CWaitCursor wait;
		SBatchOcrResult result = ReadRegionWithOcr(key, glyph.image_width, glyph.image_height,
			_ocr_preset, _ocr_threshold, WhitelistForRegion(glyph.example_region));
		found = _ocr_cache.insert(std::make_pair(key, result)).first;
	}
	const SOcrSuggestion suggestion = MakeSuggestion(found->second, glyph);
	CString info = suggestion.info;
	bool prefill = suggestion.has_char;
	if (prefill && suggestion.confidence < _ocr_min_confidence) {
		info += " - below minimum, not used";
		prefill = false;
	}
	if (prefill && font_prefilled) prefill = false;		// the font suggestion has priority
	SetDlgItemText(IDC_BATCH_OCR_RESULT, info);
	if (prefill) {
		const char text[2] = { suggestion.ch, 0 };
		_character.SetWindowText(text);
		_character.SetSel(0, -1);
	}
	_character.SetFocus();
	if (suggestion.cut > 0 && !font_prefilled) {
		_cut = suggestion.cut;
		return true;
	}
	return false;
}

void CDlgBatchFonts::OcrOptionsChanged() {
	ReadOcrOptions();
	_ocr_cache.clear();
	if (SuggestAll()) ShowGlyph(true);
	_character.SetFocus();
}

void CDlgBatchFonts::OnBnClickedOcrEnable() { OcrOptionsChanged(); }
void CDlgBatchFonts::OnCbnSelchangeOcrPreset() { OcrOptionsChanged(); }
void CDlgBatchFonts::OnEnKillfocusOcrOption() {
	const int old_threshold = _ocr_threshold, old_confidence = _ocr_min_confidence;
	ReadOcrOptions();
	if (old_threshold != _ocr_threshold) {
		_ocr_cache.clear();
		if (SuggestAll()) ShowGlyph(true);
	} else if (old_confidence != _ocr_min_confidence) {
		if (SuggestAll()) ShowGlyph(true);
	}
}

// ---------------------------------------------------------------------------
// Suggestion from the font files (ttf / otf) of the poker client
// ---------------------------------------------------------------------------

void CDlgBatchFonts::ReadTtfOptions() {
	_ttf_enabled = IsDlgButtonChecked(IDC_BATCH_TTF_ENABLE) == BST_CHECKED;
	_ttf_min_score = std::max(0, std::min(100, (int)GetDlgItemInt(IDC_BATCH_TTF_MINSCORE, NULL, FALSE)));
	g_ttf_enabled = _ttf_enabled;
	g_ttf_min_score = _ttf_min_score;
}

void CDlgBatchFonts::UpdateTtfInfo() {
	const int count = FontSuggest().FontCount();
	const int requested = (int)FontSuggest().RequestedFiles().size();
	CString text;
	if (requested == 0) text = "no font";
	else if (count == requested) text.Format("%d font%s", count, count == 1 ? "" : "s");
	else text.Format("%d of %d", count, requested);
	SetDlgItemText(IDC_BATCH_TTF_INFO, text);
}

// One file dialog, all the fonts of the table can be selected at once
void CDlgBatchFonts::ChooseTtfFiles() {
	CFileDialog dialog(TRUE, NULL, NULL, OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY,
		"Font files (*.ttf;*.otf)|*.ttf;*.otf|All files (*.*)|*.*||", this);
	std::vector<char> buffer(1 << 16, 0);
	dialog.m_ofn.lpstrFile = &buffer[0];
	dialog.m_ofn.nMaxFile = (DWORD)buffer.size();
	dialog.m_ofn.lpstrTitle = "Font files of the poker client (select all of them)";
	if (dialog.DoModal() != IDOK) return;
	std::vector<std::string> paths;
	for (POSITION position = dialog.GetStartPosition(); position != NULL; ) {
		const CString path = dialog.GetNextPathName(position);
		paths.push_back(std::string((LPCSTR)path));
	}
	if (paths.empty()) return;
	std::string report;
	{
		CWaitCursor wait;
		FontSuggest().LoadFiles(paths, &report);
	}
	UpdateTtfInfo();
	SaveTtfSettings();
	CString text;
	text.Format("%d of %d font file(s) can be used:\n\n%s", FontSuggest().FontCount(), (int)paths.size(), report.c_str());
	AfxMessageBox(text, FontSuggest().FontCount() > 0 ? MB_ICONINFORMATION : MB_ICONWARNING);
}

// Compares the glyph with the characters of the font files and prefills the
// character if the match is good and clear. It never accepts anything by itself.
bool CDlgBatchFonts::SuggestFromFonts() {
	SetDlgItemText(IDC_BATCH_TTF_RESULT, "");
	_ttf_last_valid = false;
	if (!_ttf_enabled || _current < 0 || _current >= (int)glyphs.size()) return false;
	const SBatchGlyph &glyph = glyphs[_current];
	if (glyph.assigned) return false;
	if (FontSuggest().FontCount() == 0) {
		SetDlgItemText(IDC_BATCH_TTF_RESULT, "Fonts: no usable font file - click \"Fonts...\"");
		return false;
	}
	const bool numeric = !WhitelistForRegion(glyph.example_region).empty();
	_ttf_last = FontSuggest().Match(glyph.font.x, glyph.font.x_count, numeric, glyph.group);
	if (!_ttf_last.found) {
		SetDlgItemText(IDC_BATCH_TTF_RESULT, "Fonts: no similar character (glued characters, or another font?)");
		return false;
	}
	_ttf_last_valid = true;
	_ttf_last_glyph = _current;
	const int percent = (int)(_ttf_last.score * 100.0 + 0.5);
	CString info;
	bool prefill = false;
	if (percent < _ttf_min_score) {
		info.Format("Fonts: '%c'  (%d %%, %s) - below minimum, not used",
			_ttf_last.ch, percent, _ttf_last.description.c_str());
	} else if (_ttf_last.ambiguous) {
		info.Format("Fonts: '%c' %d %% or '%c' %d %% - look-alikes, check the picture",
			_ttf_last.ch, percent, _ttf_last.runner_up_ch, (int)(_ttf_last.runner_up * 100.0 + 0.5));
	} else {
		info.Format("Fonts: '%c'  (%d %%, %s)", _ttf_last.ch, percent, _ttf_last.description.c_str());
		prefill = true;
	}
	SetDlgItemText(IDC_BATCH_TTF_RESULT, info);
	if (prefill) {
		const char text[2] = { _ttf_last.ch, 0 };
		_character.SetWindowText(text);
		_character.SetSel(0, -1);
	}
	_character.SetFocus();
	return prefill;
}

// Fonts first; the OCR then only adds its own reading (and a cut for glued characters)
bool CDlgBatchFonts::SuggestAll() {
	const bool font_prefilled = SuggestFromFonts();
	return SuggestFromOcr(font_prefilled);
}

void CDlgBatchFonts::TtfOptionsChanged() {
	ReadTtfOptions();
	SaveTtfSettings();
	if (SuggestAll()) ShowGlyph(true);
	_character.SetFocus();
}

void CDlgBatchFonts::OnBnClickedTtfEnable() {
	ReadTtfOptions();
	if (_ttf_enabled && FontSuggest().FontCount() == 0) {
		ChooseTtfFiles();
		if (FontSuggest().FontCount() == 0) CheckDlgButton(IDC_BATCH_TTF_ENABLE, BST_UNCHECKED);
	}
	TtfOptionsChanged();
}

void CDlgBatchFonts::OnBnClickedTtfFiles() {
	ChooseTtfFiles();
	if (FontSuggest().FontCount() > 0) CheckDlgButton(IDC_BATCH_TTF_ENABLE, BST_CHECKED);
	TtfOptionsChanged();
}

void CDlgBatchFonts::OnEnKillfocusTtfOption() {
	const int old_score = _ttf_min_score;
	ReadTtfOptions();
	if (old_score != _ttf_min_score) {
		SaveTtfSettings();
		if (SuggestAll()) ShowGlyph(true);
	}
}

void CDlgBatchFonts::OnBnClickedSplit() {
	SplitAtCut();
}

bool CDlgBatchFonts::ConfirmFinish() {
	CString text;
	text.Format("Add %d character(s) to the fonts?", AssignedCount());
	return AfxMessageBox(text, MB_YESNO | MB_ICONQUESTION) == IDYES;
}

void CDlgBatchFonts::NextGlyph() {
	if (_current + 1 < (int)glyphs.size()) {
		_current++;
		ShowGlyph();
	} else if (ConfirmFinish()) {
		EndDialog(IDOK);
	} else {
		ShowGlyph();	// stay on the last one, the user may go back
	}
}

// Enter: accept the typed character and go to the next one
void CDlgBatchFonts::OnOK() {
	// Enter in one of the OCR option fields only applies the option
	CWnd *focus = GetFocus();
	if (focus != NULL && (focus->GetSafeHwnd() == GetDlgItem(IDC_BATCH_OCR_THRESHOLD)->GetSafeHwnd()
		|| focus->GetSafeHwnd() == GetDlgItem(IDC_BATCH_OCR_MINCONF)->GetSafeHwnd())) {
		OcrOptionsChanged();
		return;
	}
	if (focus != NULL && focus->GetSafeHwnd() == GetDlgItem(IDC_BATCH_TTF_MINSCORE)->GetSafeHwnd()) {
		TtfOptionsChanged();
		return;
	}
	CString typed;
	_character.GetWindowText(typed);
	if (typed.GetLength() != 1) {
		MessageBox("Type exactly one character, or click Skip.", "Batch fonts", MB_OK | MB_ICONINFORMATION);
		_character.SetFocus();
		return;
	}
	SBatchGlyph &glyph = glyphs[_current];
	glyph.font.ch = typed.GetAt(0);
	// The user agrees with one of the font suggestions: the font and size of it
	// are the better guess for the following characters of this font group.
	if (_ttf_last_valid && _ttf_last_glyph == _current) {
		for (size_t i = 0; i < _ttf_last.top.size(); ++i) {
			const SFontChoice &choice = _ttf_last.top[i];
			if (choice.ch == glyph.font.ch && choice.score * 100.0 >= _ttf_min_score - 10) {
				FontSuggest().Vote(glyph.group, choice.style_id);
				break;
			}
		}
	}
	glyph.assigned = true;
	glyph.skipped = false;
	glyph.previous_ch = 0;
	NextGlyph();
}

// Space skips the current character, so the whole batch can be done with the
// keyboard only: type a character + Enter, or Space if it can't be identified.
// (Space is never a character of a font, it is background.)
BOOL CDlgBatchFonts::PreTranslateMessage(MSG *msg) {
	if (msg->message == WM_KEYDOWN
		&& (msg->wParam == VK_LEFT || msg->wParam == VK_RIGHT || msg->wParam == VK_DOWN || msg->wParam == VK_PRIOR)) {
		CWnd *focus = GetFocus();
		if (focus != NULL && (focus->GetSafeHwnd() == _character.GetSafeHwnd()
			|| focus->GetSafeHwnd() == _pixels.GetSafeHwnd()
			|| focus->GetSafeHwnd() == GetSafeHwnd())) {
			if (msg->wParam == VK_LEFT) MoveCut(-1);
			else if (msg->wParam == VK_RIGHT) MoveCut(+1);
			else if ((msg->lParam & 0x40000000) == 0) {		// no auto-repeat
				if (msg->wParam == VK_PRIOR) OnBnClickedBack();	// Page Up = Back
				else SplitAtCut();
			}
			return TRUE;
		}
	}
	if (msg->message == WM_KEYDOWN && msg->wParam == VK_SPACE) {
		CWnd *focus = GetFocus();
		if (focus != NULL && (focus->GetSafeHwnd() == _character.GetSafeHwnd()
			|| focus->GetSafeHwnd() == _pixels.GetSafeHwnd()
			|| focus->GetSafeHwnd() == GetSafeHwnd())) {
			// Ignore the auto-repeat of a held key, it must not skip everything
			const bool is_repeat = (msg->lParam & 0x40000000) != 0;
			if (!is_repeat) OnBnClickedSkip();
			return TRUE;
		}
	}
	return CDialog::PreTranslateMessage(msg);
}

void CDlgBatchFonts::OnBnClickedSkip() {
	SBatchGlyph &glyph = glyphs[_current];
	glyph.assigned = false;
	glyph.skipped = true;
	glyph.previous_ch = 0;
	NextGlyph();
}

// Back: the font that was recorded for the previous glyph is erased (it is not
// added to the tablemap) and proposed again, so a typing mistake can be redone.
void CDlgBatchFonts::OnBnClickedBack() {
	if (_current > 0) {
		_current--;
		SBatchGlyph &glyph = glyphs[_current];
		if (glyph.assigned) {
			glyph.previous_ch = glyph.font.ch;
			glyph.assigned = false;
		}
		glyph.skipped = false;
		ShowGlyph();
	}
}

void CDlgBatchFonts::OnBnClickedFinish() {
	if (AssignedCount() == 0) {
		OnCancel();
		return;
	}
	if (ConfirmFinish()) EndDialog(IDOK);
}

// Shows the text region where the character was found, magnified, with a red
// frame around the unknown character: that is what helps to recognise it.
void CDlgBatchFonts::OnDrawItem(int control_id, LPDRAWITEMSTRUCT draw_item) {
	if (control_id != IDC_BATCH_IMAGE) {
		CDialog::OnDrawItem(control_id, draw_item);
		return;
	}
	CDC *dc = CDC::FromHandle(draw_item->hDC);
	const CRect area(draw_item->rcItem);
	dc->FillSolidRect(area, RGB(48, 48, 48));
	if (_current < 0 || _current >= (int)glyphs.size()) return;
	const SBatchGlyph &glyph = glyphs[_current];
	if (!glyph.image || glyph.image_width <= 0 || glyph.image_height <= 0) return;

	// Integer zoom when it gets bigger (sharp pixels), smaller if it doesn't fit
	double scale = std::min((double)area.Width() / glyph.image_width,
		(double)area.Height() / glyph.image_height);
	if (scale >= 1.0) scale = std::min(12.0, floor(scale));
	const int width = std::max(1, (int)(glyph.image_width * scale + 0.5));
	const int height = std::max(1, (int)(glyph.image_height * scale + 0.5));
	const int x0 = area.left + (area.Width() - width) / 2;
	const int y0 = area.top + (area.Height() - height) / 2;

	CDC memory_dc;
	memory_dc.CreateCompatibleDC(dc);
	HGDIOBJ old_bitmap = ::SelectObject(memory_dc.GetSafeHdc(), glyph.image.get());
	dc->SetStretchBltMode(COLORONCOLOR);	// nearest neighbour: no blur
	dc->StretchBlt(x0, y0, width, height, &memory_dc, 0, 0, glyph.image_width, glyph.image_height, SRCCOPY);
	::SelectObject(memory_dc.GetSafeHdc(), old_bitmap);

	// Red frame around the unknown character
	CPen pen(PS_SOLID, 2, RGB(255, 0, 0));
	CPen *old_pen = dc->SelectObject(&pen);
	CBrush *old_brush = (CBrush *)dc->SelectStockObject(NULL_BRUSH);
	dc->Rectangle(x0 + (int)(glyph.box.left * scale) - 2,
		y0 + (int)(glyph.box.top * scale) - 2,
		x0 + (int)((glyph.box.right + 1) * scale) + 2,
		y0 + (int)((glyph.box.bottom + 1) * scale) + 2);
	dc->SelectObject(old_brush);
	dc->SelectObject(old_pen);

	// Yellow line: where the glyph would be cut
	if (_cut > 0) {
		CPen cut_pen(PS_SOLID, 2, RGB(255, 220, 0));
		old_pen = dc->SelectObject(&cut_pen);
		const int x = x0 + (int)((glyph.box.left + _cut) * scale);
		dc->MoveTo(x, y0 + (int)(glyph.box.top * scale) - 4);
		dc->LineTo(x, y0 + (int)((glyph.box.bottom + 1) * scale) + 4);
		dc->SelectObject(old_pen);
	}
}

void CDlgBatchFonts::OnCancel() {
	if (AssignedCount() > 0) {
		CString text;
		text.Format("Discard the %d character(s) you typed?", AssignedCount());
		if (AfxMessageBox(text, MB_YESNO | MB_ICONQUESTION) != IDYES) return;
	}
	EndDialog(IDCANCEL);
}


// ---------------------------------------------------------------------------
// Dialog: which kinds of regions to scan
// ---------------------------------------------------------------------------
BEGIN_MESSAGE_MAP(CDlgBatchFilter, CDialog)
	ON_BN_CLICKED(IDC_BATCH_FILTER_ALL, &CDlgBatchFilter::OnBnClickedAll)
	ON_BN_CLICKED(IDC_BATCH_FILTER_NONE, &CDlgBatchFilter::OnBnClickedNone)
END_MESSAGE_MAP()

CDlgBatchFilter::CDlgBatchFilter(CWnd *parent) : CDialog(IDD, parent) {
	for (int i = 0; i < k_batch_cat_count; ++i) counts[i] = 0;
	mask = (1u << k_batch_cat_count) - 1;
}

BOOL CDlgBatchFilter::OnInitDialog() {
	CDialog::OnInitDialog();
	static const char *k_names[k_batch_cat_count] = {
		"Names", "Balances", "Bets", "Pots", "Button labels / bet edit", "Other" };
	for (int i = 0; i < k_batch_cat_count; ++i) {
		CString text;
		text.Format("%s (%d region%s)", k_names[i], counts[i], counts[i] == 1 ? "" : "s");
		SetDlgItemText((IDC_BATCH_FILTER_FIRST + i), text);
		CheckDlgButton((IDC_BATCH_FILTER_FIRST + i),
			(counts[i] > 0 && (mask & (1u << i))) ? BST_CHECKED : BST_UNCHECKED);
		GetDlgItem((IDC_BATCH_FILTER_FIRST + i))->EnableWindow(counts[i] > 0);
	}
	return TRUE;
}

void CDlgBatchFilter::SetAll(bool checked) {
	for (int i = 0; i < k_batch_cat_count; ++i) {
		if (counts[i] > 0) CheckDlgButton((IDC_BATCH_FILTER_FIRST + i), checked ? BST_CHECKED : BST_UNCHECKED);
	}
}

void CDlgBatchFilter::OnBnClickedAll()  { SetAll(true); }
void CDlgBatchFilter::OnBnClickedNone() { SetAll(false); }

void CDlgBatchFilter::OnOK() {
	mask = 0;
	for (int i = 0; i < k_batch_cat_count; ++i) {
		if (IsDlgButtonChecked((IDC_BATCH_FILTER_FIRST + i)) == BST_CHECKED) mask |= (1u << i);
	}
	if (mask == 0) {
		AfxMessageBox("Please check at least one kind of region.", MB_ICONINFORMATION);
		return;
	}
	CDialog::OnOK();
}
