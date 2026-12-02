// fonstest - tests for fontstash fonsBreakLines: fixed cases (breakCases), then random strings checked for
//  dropped or repeated text, rows exceeding maxChars, and incorrect row bounds
// Usage: fonstest [font.ttf] [number of random strings (default: run forever, printing OK for each)]

#define FONTSTASH_IMPLEMENTATION
#include "fontstash.h"

#ifndef FONSTEST_FONT
#define FONSTEST_FONT "fonts/Roboto-Regular.ttf"
#endif

#include <string>
#include <random>
#include <locale>         // std::wstring_convert
#include <codecvt>        // std::codecvt_utf8

inline bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// note these are not thread-safe because wstring_convert is static; try thread_local!
static std::string utf32_to_utf8(const std::u32string& str32)
{
  static std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> cv;
  return cv.to_bytes(str32);
}

static std::u32string utf8_to_utf32(const char* str8)
{
  static std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> cv;
  return cv.from_bytes(str8);
}

static std::mt19937 randGen;
unsigned int randpp() { return randGen(); }

//static std::string defaultRandomChars = "0123456789" "ABCDEFGHIJKLMNOPQRSTUVWXYZ" "abcdefghijklmnopqrstuvwxyz";
static std::string randomStr(const unsigned int len, const std::u32string& charset)
{
  std::u32string s(len, 0);
  for(unsigned int ii = 0; ii < len; ++ii)
    s[ii] = charset[randpp() % (charset.size() - 1)];
  return utf32_to_utf8(s);
}

static bool epsEq(float a, float b, float eps = 0.01) { return std::abs(a - b) < eps; }

// expected row bounds, computed like fonsBreakLines: glyph quads of non-whitespace chars only (fonsTextBounds
//  includes the origin and whitespace glyphs), or line bounds for an empty row
static void rowBounds(FONSstate* state, const char* start, const char* end, float* b)
{
  FONStextIter iter;
  FONSquad q;
  bool empty = true;
  b[0] = b[1] = 1e6f;
  b[2] = b[3] = -1e6f;
  fonsTextIterInit(state, &iter, 0, 0, start, end, FONS_GLYPH_BITMAP_OPTIONAL);
  while(fonsTextIterNext(state, &iter, &q)) {
    unsigned int c = iter.codepoint;
    if(c == 9 || c == 10 || c == 11 || c == 12 || c == 13 || c == 32) continue;
    empty = false;
    b[0] = std::min(b[0], q.x0);  b[1] = std::min(b[1], q.y0);
    b[2] = std::max(b[2], q.x1);  b[3] = std::max(b[3], q.y1);
  }
  if(empty) {
    b[0] = b[1] = b[2] = b[3] = 0;
    fonsLineBounds(state, 0, &b[1], &b[3]);
  }
}

// rows joined with '|'
static std::string breakLines(FONSstate* state, const std::string& str, int maxChars)
{
  FONStextRow rows[100];
  int nrows = fonsBreakLines(state, str.c_str(), str.c_str() + str.size(), -maxChars, rows, 100);
  std::string res;
  for(int ii = 0; ii < nrows; ++ii)
    res.append(ii > 0 ? "|" : "").append(rows[ii].start, rows[ii].end);
  return res;
}

struct BreakCase { const char* str; int maxChars; const char* expected; };
static const BreakCase breakCases[] = {
  {"Main St / Broadway", 8, "Main St|/|Broadway"},  // dash after space starts a word (no repeated text)
  {"abc--defgh", 4, "abc-|-|defg|h"},  // dash after dash starts a word
  {"aaaa bbbbbb cccccc", 5, "aaaa|bbbbb|b|ccccc|c"},  // maxChars applies to every row
  {"abcdefghijklmnop", 5, "abcde|fghij|klmno|p"},
  {"one\r\n\r\ntwo", 20, "one||two"},  // \r\n is one newline, blank line kept
  {"one\n\ntwo", 20, "one||two"},
  {"one\n\rtwo", 20, "one||two"},  // \n\r is two newlines
  {"ab cd\u00a0ef", 7, "ab|cd\u00a0ef"},  // no break at NBSP
  {"", 5, ""},
  {"   \t  ", 5, ""},  // whitespace only
  {"  abc  ", 5, "abc"},  // leading and trailing whitespace trimmed
  {"aa    bb", 4, "aa|bb"},  // whitespace at break dropped
  {"ab\tcd", 3, "ab|cd"},  // tab is a break opportunity
  {"aaaa\nbbbb", 4, "aaaa|bbbb"},  // newline resets char count
  {"abc\n", 5, "abc"},  // trailing newline does not add a row
  {"abc\n\n", 5, "abc|"},  // ... but a trailing blank line does
  {"\nabc", 5, "|abc"},  // leading blank line
  {"abcdefg hi", 3, "abc|def|g|hi"},  // forced breaks in long word, then break at space
  {"well-known", 6, "well-|known"},  // break after dash
  {"abc -123", 6, "abc|-123"},  // no break after "<space>-" (likely a negative number)
  {"-12345", 3, "-12|345"},  // ... or after "-" at start of text or line, or after tab
  {"x\n-12345\t-6789", 3, "x|-12|345|-67|89"},
  {"path/to/file", 6, "path/|to/|file"},  // break after slash
  {"1990\u20132000", 5, "1990\u2013|2000"},  // break after en dash
  {"\u00e9\u00e9\u00e9\u00e9\u00e9", 3, "\u00e9\u00e9\u00e9|\u00e9\u00e9"},  // maxChars counts codepoints
  {"\u65b0\u5317\u5927\u90fd\u6703\u516c\u5712", 3, "\u65b0\u5317\u5927|\u90fd\u6703\u516c|\u5712"},  // break between CJK chars
  {"abc\u65b0\u5317", 4, "abc\u65b0|\u5317"},  // break before CJK char
  {"\u65b0\u5317 abc", 4, "\u65b0\u5317|abc"},
};

int main(int argc, char* argv[])
{
  std::u32string charset = utf8_to_utf32("\n\r\t      abcdefghijklmnopqrstuvwxyz-/\u65b0\u5317\u5927\u90fd\u6703\u516c\u5712\u2013\u00a0");
  //std::u32string charset = utf8_to_utf32("\n\t      abcdefghijklmnopqrstuvwxyz-/");

  FONSparams fonsParams = {0};
  //fonsParams.sdfPadding = 4;
  //fonsParams.sdfPixelDist = 32;
  fonsParams.flags = FONS_ZERO_TOPLEFT;  //| FONS_DELAY_LOAD | FONS_SUMMED;
  fonsParams.atlasBlockHeight = 0;
  FONScontext* fons = fonsCreateInternal(&fonsParams);
  const char* sanspath = argc > 1 && argv[1][0] ? argv[1] : FONSTEST_FONT;  // "" for default
  int sans = fonsAddFont(fons, "sans", sanspath);
  if(sans < 0) { printf("Unable to load font %s\n", sanspath); return -1; }

  FONSstate state;
  fonsInitState(fons, &state);
  fonsSetFont(&state, sans);
  fonsSetSize(&state, 12);

  int failures = 0;
  for(const BreakCase& bc : breakCases) {
    std::string res = breakLines(&state, bc.str, bc.maxChars);
    if(res != bc.expected) {
      printf("ERROR: '%s' (maxChars %d) -> '%s', expected '%s'\n", bc.str, bc.maxChars, res.c_str(), bc.expected);
      ++failures;
    }
  }
  printf("%d of %d fixed cases failed\n", failures, int(sizeof(breakCases)/sizeof(breakCases[0])));

  // optional second argument: number of random strings to test (default: run forever)
  long maxRuns = argc > 2 ? atol(argv[2]) : -1;
  long nruns = 0, nfailed = 0;
  int rowWidth = 15;

  FONStextRow rows[100];
  float bounds[4];
  while(maxRuns < 0 || nruns < maxRuns) {
    ++nruns;
    std::string wrapped;
    std::string str = randomStr(rowWidth + (randpp() % (4*rowWidth)) - 1, charset);
    //std::string str = "ntf c\u65b0z\u5317-s i\u5317 \u5712np \n\u65b0qlo zz z z te\tlqebq\u5317\u6703yinnnijvt";
    const char* start = str.c_str();
    const char* end = start + str.size();

    size_t nrows = fonsBreakLines(&state, start, end, -rowWidth, rows, 100);
    const char* curr = start;
    bool ok = true;
    for(size_t ii = 0; ii < nrows; ++ii) {
      auto& row = rows[ii];
      unsigned int utf8state = 0, codepoint = 0, ncodepts = 0;
      for (const char* s = row.start; s < row.end; ++s) {
        if (fons__decutf8(&utf8state, &codepoint, *(const unsigned char*)s))
          continue;
        ++ncodepts;
      }
      if(int(ncodepts) > rowWidth) { printf("ERROR: row %d excess width %d\n", int(ii), ncodepts); ok = false; }
      //if((ii > 0 && isSpace(row.start[0])) || isSpace(row.end[-1])) { printf("ERROR: row %d not trimmed for: %s\n", ii, start); }

      rowBounds(&state, row.start, row.end, bounds);
      if(!epsEq(bounds[0], row.minx) || !epsEq(bounds[1], row.miny)
          || !epsEq(bounds[2], row.maxx) || !epsEq(bounds[3], row.maxy)) {
        printf("ERROR: incorrect bounds for row %d\n", int(ii)); ok = false;
      }

      if(row.start < curr) { printf("ERROR: row %d overlaps previous row\n", int(ii)); ok = false; }
      for(; curr < row.start; ++curr) {
        if(!isSpace(*curr)) { printf("ERROR: row %d missing character(s)\n", int(ii)); ok = false; break; }
      }
      curr = row.end;
      wrapped.append(row.start, row.end).append("\n");
    }
    for(; ok && curr < end; ++curr) {
      if(!isSpace(*curr)) { printf("ERROR: last row missing character(s)\n"); ok = false; }
    }

    if(!ok) { ++nfailed; printf("ORIGINAL:\n'%s'\nWRAPPED:\n'%s'\n", start, wrapped.c_str()); }
    else if(maxRuns < 0) { printf("OK\n"); }
  }

  printf("%ld of %ld random strings failed\n", nfailed, nruns);
  return failures || nfailed ? 1 : 0;
}
