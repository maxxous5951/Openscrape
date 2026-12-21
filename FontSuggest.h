//******************************************************************************
//
// This file is part of the OpenHoldem project
//    Source code:           https://github.com/OpenHoldem/openholdembot/
//    Forums:                http://www.maxinmontreal.com/forums/index.php
//    Licensed under GPL v3: http://www.gnu.org/licenses/gpl.html
//
//******************************************************************************
//
// Purpose: Suggests the character of an unknown glyph (batch fonts) from the
//   font files (ttf / otf) of the poker client.
//
//   The characters of all loaded font files are rendered with GDI at many
//   pixel sizes (aliased and anti-aliased with several thresholds) and
//   converted to the same representation as the fonts of the tablemap:
//   one 32 bit value per pixel column, the lowest pixel row is bit 0.
//   An unknown glyph is compared with all of them (overlap of the pixels,
//   small shifts allowed) and the best character is suggested.
//
//   Nothing in here is added to the tablemap: it only helps to type the
//   right character, the user still has to accept it.
//
//   No MFC in this file (plain Win32 + STL).
//
//******************************************************************************

#ifndef INC_FONTSUGGEST_H
#define INC_FONTSUGGEST_H

#include <map>
#include <string>
#include <utility>
#include <vector>

struct SFontChoice {
	char		ch;
	double		score;
	int			style_id;		// font file + pixel size + rendering, see Vote()
};

struct SFontMatch {
	bool		found;			// at least one candidate of a similar size
	char		ch;				// best character (ANSI)
	double		score;			// 0..1 (1 = identical pixels)
	char		runner_up_ch;	// best score of a DIFFERENT character (0 = none)
	double		runner_up;
	bool		ambiguous;		// the runner-up is (nearly) as good, or a look-alike (o O 0, l 1 I ...)
	int			style_id;		// style of the best character
	std::string	description;	// "Roboto-Regular 14px"
	std::vector<SFontChoice> top;	// the best characters (best first), to learn from what the user types
	SFontMatch() : found(false), ch(0), score(0.0), runner_up_ch(0), runner_up(0.0), ambiguous(false), style_id(-1) {}
};

class CFontSuggest {
public:
	CFontSuggest();
	~CFontSuggest();

	// Replaces the loaded fonts. Fonts are only loaded for this process
	// (FR_PRIVATE), nothing gets installed. Returns the number of usable files.
	// "report" (optional) gets one line per file: loaded or why not.
	int LoadFiles(const std::vector<std::string> &paths, std::string *report);

	int FontCount() const { return (int)_faces.size(); }
	// The files that were asked for (also the ones that could not be loaded)
	const std::vector<std::string> &RequestedFiles() const { return _requested; }

	// The comparison. column_count / columns as in STablemapFont (x_count / x).
	// "prefer_numeric": balance, bet, pot regions - digits and money symbols win
	// ties against letters. "group": font group t0..t9, used for Vote().
	// The first call after LoadFiles() renders the characters (takes a few seconds).
	SFontMatch Match(const unsigned int *columns, int column_count, bool prefer_numeric, int group);

	// The user accepted the suggestion: the same font file, size and rendering
	// get a small bonus for the following glyphs of that font group.
	void Vote(int group, int style_id);

private:
	struct SFace {
		std::string		path;
		std::string		title;		// file name without folder and extension
		std::wstring	family;		// name known by GDI
		bool			bold;
		bool			italic;
	};
	struct SCandidate {
		char			ch;
		unsigned char	width;		// pixel columns (1..31)
		unsigned char	height;		// pixel rows (1..31)
		int				style_id;
		size_t			offset;		// first of "width" columns in _pool
	};

	void Unload();
	void EnsureBuilt();
	void Build();
	void AddCandidate(char ch, int style_id, int width, int height, const std::vector<unsigned int> &columns);
	bool VerifyFace(const SFace &face);

	std::vector<SFace>				_faces;
	std::vector<std::string>		_requested;
	std::vector<SCandidate>			_candidates;
	std::vector<unsigned int>		_pool;
	bool							_built;
	std::map<std::pair<int, int>, int>	_votes_style;		// (group, style_id)
	std::map<std::pair<int, int>, int>	_votes_size;		// (group, style_id / 10)
};

CFontSuggest &FontSuggest();

#endif // INC_FONTSUGGEST_H
