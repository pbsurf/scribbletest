// Tests for TextEdit (ugui/textedit.cpp): editing, cursor movement, selection, clipboard, mouse input, scrolling,
//  and multi-line mode (hard newlines, soft wrap, row navigation, vertical growth and scrolling)
// All input is real input (events through the event loop, via UiDriver) to a TextEdit in a modal dialog; state is
//  checked w/ TextEdit accessors (text, selection, caretRect)
// Positions: caretRect(idx) is checked for consistency w/ hit testing (clicking at caretRect(idx) puts cursor at
//  idx) and w/ visibility (caret inside the widget after scrolling), so tests don't depend on font metrics

#include "scribbletest.h"
#include "scribbleapp.h"
#include "application.h"
#include "ugui/uidriver.h"
#include "ugui/textedit.h"
#include "ugui/svggui_platform.h"
#include "headless.h"
#include "ulib/platformutil.h"
#include "ulib/stringutil.h"
#include <thread>
#include <chrono>
#include <algorithm>

namespace {

struct TextEditFixture
{
  UiDriver& ui;
  Dialog* dialog = NULL;
  int nAccept = 0, nCancel = 0, nChanged = 0;
  bool closed = false;  // dialog closed (other than by close())
  std::string lastChanged;

  std::string outDir;  // for snapshots

  TextEditFixture(UiDriver& _ui, const std::string& _outDir = "") : ui(_ui), outDir(_outDir) {}

  // save window image for inspection; returns number of pixels differing between last partial redraw and a
  //  full redraw (should be 0), and saves full redraw too if any
  int snapshot(const std::string& name)
  {
    Application::layoutAndDraw();
    Image partial = headlessReadWindow();
    SvgGui* gui = ScribbleApp::gui;
    gui->fullRedraw = true;
    gui->closedWindowBounds.rectUnion(Application::painter->deviceRect);  // force redraw
    Application::layoutAndDraw();
    gui->fullRedraw = false;
    Image full = headlessReadWindow();
    int ndiff = 0;
    if(partial.width == full.width && partial.height == full.height) {
      const unsigned char* p0 = partial.constBytes();
      const unsigned char* p1 = full.constBytes();
      for(int ii = 0; ii < partial.width*partial.height; ++ii) {
        for(int c = 0; c < 4; ++c) {
          if(std::abs(int(p0[4*ii + c]) - int(p1[4*ii + c])) > 8) { ++ndiff; break; }
        }
      }
    }
    if(!outDir.empty()) {
      saveImagePNG(partial, outDir + "/textedit-" + name + ".png");
      if(ndiff > 0)
        saveImagePNG(full, outDir + "/textedit-" + name + "-full.png");
    }
    return ndiff;
  }

  void show(std::initializer_list<Widget*> widgets)
  {
    dialog = createDialog("TextEdit Test");
    Widget* body = dialog->selectFirst(".body-container");
    body->setMargins(8, 8);
    for(Widget* w : widgets)
      body->addWidget(w);
    dialog->acceptBtn = dialog->addButton("OK", [this](){ ++nAccept; });
    dialog->cancelBtn = dialog->addButton("Cancel", [this](){ ++nCancel; });
    Window* parent = ScribbleApp::gui->windows.front();
    Rect pbbox = parent->winBounds();
    dialog->setWinBounds(Rect::centerwh(pbbox.center(), 600, 500));
    Application::asyncDialog(dialog, [this](int){ closed = true; });
    settle();
  }

  // returns false if dialog was closed unexpectedly
  bool close()
  {
    bool wasOpen = !closed;
    if(dialog && !closed)
      dialog->finish(Dialog::CANCELLED);  // asyncDialog deletes dialog
    dialog = NULL;
    settle();
    return wasOpen;
  }

  // run event loop until queued input has been sent and processed: queued mouse events and steps are sent by
  //  uiDriverPoll() at end of layoutAndDraw(), so the queue can be empty while the last events sent are still
  //  waiting in platform event queue - keep going for minIters iterations after queue becomes empty (previously,
  //  w/ minIters iterations total, events sent late on a slow machine (CI) were processed only by next action)
  void settle(int minIters = 4)
  {
    for(int ii = 0, idle = 0; ii < 1000; ++ii) {
      bool busy = ui.mousePending() || ui.pendingSteps() > 0;
      idle = busy ? 0 : idle + 1;
      if(idle > minIters) break;
      platformProcessEvents(false);
      Application::layoutAndDraw();
      if(busy)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }

  void key(SDL_Keycode sym, Uint16 mods = 0, int n = 1) { while(n-- > 0) ui.key(sym, mods); settle(); }
  // text input only (no click to focus); '\n' sent as Return key press
  void typeText(const std::string& s) { ui.typeText(s); settle(); }

  Point caretPt(TextEdit* te, int idx) { return te->caretRect(idx).center(); }

  // nclicks quick clicks at p (window coords)
  void clickAt(Point p, int nclicks = 1)
  {
    for(int ii = 0; ii < nclicks; ++ii) {
      ui.queueMouse(UiDriver::MOUSE_DOWN, p, ii > 0 ? 60 : 0);
      ui.queueMouse(UiDriver::MOUSE_UP, p, 60);
    }
    settle();
    // wait long enough that next click isn't counted as multi-click
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    settle();
  }

  void dragFromTo(Point p0, Point p1)
  {
    ui.queueMouse(UiDriver::MOUSE_DOWN, p0, 0);
    for(int ii = 1; ii <= 5; ++ii)
      ui.queueMouse(UiDriver::MOUSE_MOVE, p0 + (p1 - p0)*(ii/5.0), 30);
    ui.queueMouse(UiDriver::MOUSE_UP, p1, 30);
    settle();
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    settle();
  }

  // click to focus (at end of text, so existing text and cursor pos are irrelevant)
  void focus(TextEdit* te)
  {
    if(te->window()->focusedWidget != te) {
      ui.click(te);
      settle();
    }
  }
};

std::string selStr(TextEdit* te) { return fstring("sel=%d,%d", te->selectionStart(), te->selectionEnd()); }

// text w/ newlines shown as \n for messages
std::string esc(const std::string& s)
{
  std::string r;
  for(char c : s) {
    if(c == '\n') r += "\\n";
    else if(c == '\t') r += "\\t";
    else if(c == '\r') r += "\\r";
    else r.push_back(c);
  }
  return r;
}

}  // namespace

void ScribbleTest::runTextEditTests()
{
  nFailed = 0;
  int nchecks = 0;
  std::string details;
  std::string section;
  UiDriver ui(ScribbleApp::gui);
  Application::uiDriver = &ui;
  ui.modalTimeout = 0;  // test dialogs are closed by the test, not by the watchdog
  int prevMaxLength = TextEdit::defaultMaxLength;
  auto check = [&](bool ok, const std::string& what) {
    ++nchecks;
    if(!ok) {
      ++nFailed;
      details += "textedit FAIL: " + section + ": " + what + "\n";
    }
    return ok;
  };
  auto checkUi = [&](const std::string& what) {
    bool ok = ui.errors.empty();
    check(ok, what + (ok ? "" : ": " + joinStr(ui.errors, "\n")));
    ui.errors.clear();
    return ok;
  };
  auto checkState = [&](TextEdit* te, const std::string& text, int s0, int s1, const std::string& what) {
    bool ok = te->text() == text && te->selectionStart() == s0 && te->selectionEnd() == s1
        && te->getCursorPos() == s1;
    return check(ok, what + fstring(": expected \"%s\" sel=%d,%d, got \"%s\" %s cursor=%d", esc(text).c_str(),
        s0, s1, esc(te->text()).c_str(), selStr(te).c_str(), te->getCursorPos()));
  };
  // caret for each index in [i0, i1) is inside widget's bounds and clicking on it puts cursor there
  auto checkHitTest = [&](TextEditFixture& f, TextEdit* te, std::vector<int> idxs, const std::string& what) {
    Rect wb = te->node->bounds();
    for(int idx : idxs) {
      Rect cr = te->caretRect(idx);
      if(!check(wb.contains(cr.center()), what + fstring(": caret %d (%.1f,%.1f) not inside widget [%.0f,%.0f %.0fx%.0f]",
          idx, cr.center().x, cr.center().y, wb.left, wb.top, wb.width(), wb.height())))
        continue;
      f.clickAt(cr.center());
      check(te->getCursorPos() == idx && te->selectionStart() == idx,
          what + fstring(": click on caret %d -> cursor %d %s", idx, te->getCursorPos(), selStr(te).c_str()));
    }
  };
  Timestamp t0 = mSecSinceEpoch();

  // single-line: keyboard editing
  {
    section = "single-line keys";
    TextEditFixture f(ui);
    TextEdit* te = createTextEdit(300);
    te->onChanged = [&f](const char* s){ ++f.nChanged; f.lastChanged = s; };
    f.show({te});
    f.focus(te);
    check(te->window()->focusedWidget == te, "focused by click");
    f.typeText("hello world");
    checkState(te, "hello world", 11, 11, "typed");
    check(f.nChanged >= 1 && f.lastChanged == "hello world", fstring("onChanged: %d \"%s\"", f.nChanged, f.lastChanged.c_str()));
    f.key(SDLK_HOME);
    checkState(te, "hello world", 0, 0, "Home");
    f.key(SDLK_END);
    checkState(te, "hello world", 11, 11, "End");
    f.key(SDLK_LEFT, 0, 3);
    checkState(te, "hello world", 8, 8, "Left x3");
    f.key(SDLK_LEFT, KMOD_SHIFT, 2);
    checkState(te, "hello world", 8, 6, "Shift+Left x2");
    f.key(SDLK_RIGHT);  // collapses selection (to right side for stb_textedit)
    check(te->selectionStart() == te->selectionEnd(), "Right clears selection: " + selStr(te));
    f.key(SDLK_HOME);
    f.key(SDLK_RIGHT, KMOD_CTRL);
    check(te->getCursorPos() == 6 || te->getCursorPos() == 5, fstring("Ctrl+Right to word boundary: %d", te->getCursorPos()));
    f.key(SDLK_END);
    f.key(SDLK_LEFT, KMOD_CTRL);
    checkState(te, "hello world", 6, 6, "Ctrl+Left to word start");
    f.key(SDLK_BACKSPACE);
    checkState(te, "helloworld", 5, 5, "Backspace");
    f.key(SDLK_DELETE);
    checkState(te, "helloorld", 5, 5, "Delete");
    f.key(SDLK_z, KMOD_CTRL);
    check(te->text() == "helloworld", "Ctrl+Z undo delete: " + te->text());
    f.key(SDLK_z, KMOD_CTRL);
    check(te->text() == "hello world", "Ctrl+Z undo backspace: " + te->text());
    f.key(SDLK_y, KMOD_CTRL);
    check(te->text() == "helloworld", "Ctrl+Y redo: " + te->text());
    f.key(SDLK_a, KMOD_CTRL);
    checkState(te, "helloworld", 0, 10, "Ctrl+A");
    f.typeText("x");
    checkState(te, "x", 1, 1, "typing replaces selection");
    f.key(SDLK_BACKSPACE);
    checkState(te, "", 0, 0, "Backspace to empty");
    f.key(SDLK_BACKSPACE);
    f.key(SDLK_LEFT);
    checkState(te, "", 0, 0, "keys on empty text");
    f.typeText(u8"aé€😀b");  // 1 to 4 byte UTF-8
    checkState(te, u8"aé€😀b", 5, 5, "UTF-8 input");
    f.key(SDLK_LEFT, KMOD_SHIFT, 3);
    f.key(SDLK_BACKSPACE);
    checkState(te, u8"aé", 2, 2, "delete multibyte selection");

    // Return and Esc: not inserted, propagated to dialog (clearFocusOnDone has no effect in a dialog, since
    //  there's no focusable ancestor)
    int nchanged = f.nChanged;
    f.key(SDLK_RETURN);
    check(te->text() == u8"aé" && f.nAccept == 1, fstring("Return propagated (accept %d) and not inserted", f.nAccept));
    f.key(SDLK_ESCAPE);
    check(te->text() == u8"aé" && f.nCancel == 1, fstring("Esc propagated (cancel %d)", f.nCancel));
    check(f.nChanged == nchanged, "no onChanged for Return/Esc");

    // setText: not reported as change; newlines and tabs -> spaces; cursor at start
    nchanged = f.nChanged;
    te->setText("one\ntwo\tthree\r\n");
    f.settle();
    check(te->text() == "one two three  ", "setText cleans whitespace: \"" + esc(te->text()) + "\"");
    check(te->getCursorPos() == 0, fstring("setText cursor at start: %d", te->getCursorPos()));
    check(f.nChanged == nchanged, "setText doesn't call onChanged");
    te->setCursorPos(4);
    f.settle();
    checkState(te, "one two three  ", 4, 4, "setCursorPos");
    te->selectAll();
    f.settle();
    checkState(te, "one two three  ", 0, 15, "selectAll");
    check(f.close(), "dialog still open at end");
  }

  // single-line: clipboard and maxLength
  {
    section = "single-line clipboard";
    TextEditFixture f(ui);
    TextEdit* te = createTextEdit(300);
    te->maxLength = 10;
    f.show({te});
    f.focus(te);
    f.typeText("abcdef");
    f.key(SDLK_LEFT, KMOD_SHIFT, 3);
    f.key(SDLK_c, KMOD_CTRL);
    char* cb = SDL_GetClipboardText();
    check(cb && std::string(cb) == "def", std::string("Ctrl+C: ") + (cb ? cb : "NULL"));
    if(cb) SDL_free(cb);
    f.key(SDLK_x, KMOD_CTRL);
    checkState(te, "abc", 3, 3, "Ctrl+X");
    f.key(SDLK_HOME);
    f.key(SDLK_v, KMOD_CTRL);
    checkState(te, "defabc", 3, 3, "Ctrl+V");
    SDL_SetClipboardText("1\n2\t3");
    f.key(SDLK_v, KMOD_CTRL);
    // newlines, tabs -> spaces; "defabc" (6) + 5 chars > maxLength = 10, so only 4 chars pasted
    checkState(te, "def1 2 abc", 7, 7, "paste multi-line text -> spaces, limited by maxLength");
    f.key(SDLK_a, KMOD_CTRL);
    f.typeText("0123456789AB");
    check(te->text() == "0123456789", "typing limited by maxLength: " + te->text());
    // Ctrl+C w/o selection copies nothing (context menu "Copy" copies all)
    SDL_SetClipboardText("prev");
    f.key(SDLK_END);
    f.key(SDLK_c, KMOD_CTRL);
    cb = SDL_GetClipboardText();
    check(cb && std::string(cb) == "prev", std::string("Ctrl+C w/o selection: ") + (cb ? cb : "NULL"));
    if(cb) SDL_free(cb);
    check(f.close(), "dialog still open at end");
  }

  // read-only and password modes
  {
    section = "modes";
    TextEditFixture f(ui);
    TextEdit* ro = createTextEdit(300);
    ro->editMode = TextEdit::READ_ONLY;
    TextEdit* pw = createTextEdit(300);
    pw->editMode = TextEdit::PASSWORD;
    f.show({ro, pw});
    ro->setText("read only");
    f.focus(ro);
    f.typeText("x");
    f.key(SDLK_BACKSPACE);
    f.key(SDLK_DELETE);
    SDL_SetClipboardText("pasted");
    f.key(SDLK_v, KMOD_CTRL);
    check(ro->text() == "read only", "read-only text unchanged: " + ro->text());
    f.key(SDLK_HOME);
    f.key(SDLK_RIGHT, KMOD_SHIFT, 4);
    f.key(SDLK_c, KMOD_CTRL);
    char* cb = SDL_GetClipboardText();
    check(cb && std::string(cb) == "read", std::string("read-only copy: ") + (cb ? cb : "NULL"));
    if(cb) SDL_free(cb);
    f.focus(pw);
    f.typeText("secret");
    check(pw->text() == "secret" && UiDriver::widgetText(pw) == "******", "password text: " + UiDriver::widgetText(pw));
    // glyph positions are for displayed (bullet) text, so caret positions must still be consistent w/ clicks
    checkHitTest(f, pw, {0, 3, 6}, "password hit test");
    check(f.close(), "dialog still open at end");
  }

  // single-line: mouse input
  {
    section = "single-line mouse";
    TextEditFixture f(ui, outPath);
    TextEdit* te = createTextEdit(300);
    f.show({te});
    f.focus(te);
    f.typeText("alpha beta gamma");
    checkHitTest(f, te, {0, 1, 5, 6, 10, 16}, "hit test");
    f.dragFromTo(f.caretPt(te, 2), f.caretPt(te, 9));
    checkState(te, "alpha beta gamma", 2, 9, "drag select");
    check(f.snapshot("single-select") == 0, "partial redraw == full redraw");
    f.dragFromTo(f.caretPt(te, 13), f.caretPt(te, 7));
    checkState(te, "alpha beta gamma", 13, 7, "drag select backwards");
    f.clickAt(f.caretPt(te, 8), 2);
    check(te->text().substr(std::min(te->selectionStart(), te->selectionEnd()),
        std::abs(te->selectionEnd() - te->selectionStart())).substr(0, 4) == "beta",
        "double click selects word: " + selStr(te));
    f.clickAt(f.caretPt(te, 8), 3);
    checkState(te, "alpha beta gamma", 0, 16, "triple click selects line");
    f.clickAt(f.caretPt(te, 3));
    checkState(te, "alpha beta gamma", 3, 3, "click clears selection");
    checkUi("mouse input");
    check(f.close(), "dialog still open at end");
  }

  // single-line: horizontal scrolling
  {
    section = "single-line scroll";
    TextEditFixture f(ui);
    TextEdit* te = createTextEdit(200);
    TextEdit::defaultMaxLength = 1000;
    f.show({te});
    TextEdit::defaultMaxLength = prevMaxLength;
    te->maxLength = 1000;
    f.focus(te);
    std::string s;
    for(int ii = 0; ii < 12; ++ii)
      s += fstring("word%02d ", ii);
    f.typeText(s);
    int n = int(s.size());
    Rect wb = te->node->bounds();
    check(te->caretRect(0).left < wb.left, "start scrolled out of view");
    checkHitTest(f, te, {n, n - 3}, "end visible");
    f.key(SDLK_HOME);
    check(wb.contains(te->caretRect(0).center()), "Home scrolls to start");
    check(te->caretRect(n).left > wb.right, "end scrolled out of view");
    checkHitTest(f, te, {0, 4}, "start visible");
    for(int ii = 0; ii < 40; ++ii)
      f.key(SDLK_RIGHT);
    check(wb.contains(te->caretRect(40).center()), "Right scrolls caret into view");
    te->setText("short");
    f.settle();
    check(wb.contains(te->caretRect(0).center()) && wb.contains(te->caretRect(5).center()), "setText short text visible");
    check(f.close(), "dialog still open at end");
  }

  // SpinBox w/ editable text (uses setCursorPos and getCursorPos)
  {
    section = "spinbox";
    TextEditFixture f(ui);
    SpinBox* sb = createTextSpinBox(12.5, 1, -INFINITY, INFINITY, "%.1f", 0, true);
    f.show({sb});
    TextEdit* te = static_cast<TextEdit*>(sb->selectFirst(".textbox"));
    check(te && te->text() == "12.5", "spinbox text: " + (te ? te->text() : std::string("NULL")));
    if(te) {
      // Up/Down step the digit before the cursor
      f.clickAt(f.caretPt(te, 1));  // after '1'
      f.key(SDLK_UP);
      check(sb->value() == 22.5 && te->getCursorPos() == 1, fstring("stepdigits Up: %g cursor %d", sb->value(), te->getCursorPos()));
      f.clickAt(f.caretPt(te, 4));  // after '5'
      f.key(SDLK_DOWN);
      check(std::abs(sb->value() - 22.4) < 1E-9 && te->getCursorPos() == 4, fstring("stepdigits Down: %g cursor %d", sb->value(), te->getCursorPos()));
    }
    check(f.close(), "dialog still open at end");
  }


  // multi-line: hard line breaks, keyboard navigation between rows
  {
    section = "multi-line keys";
    TextEditFixture f(ui, outPath);
    TextEdit* te = createTextEdit(300);
    te->setMultiline(2, 5);
    te->onChanged = [&f](const char* s){ ++f.nChanged; f.lastChanged = s; };
    f.show({te});
    Rect h0 = te->node->bounds();
    real lineh = te->caretRect(0).height();
    check(lineh > 10 && lineh < 30, fstring("line height: %.1f", lineh));
    f.focus(te);
    f.typeText("line one\nline 2");
    checkState(te, "line one\nline 2", 15, 15, "typed w/ newline");
    check(f.nAccept == 0, "Return not propagated");
    check(f.lastChanged == "line one\nline 2", "onChanged w/ newline: " + esc(f.lastChanged));
    check(te->numRows() == 2, fstring("2 rows: %d", te->numRows()));
    check(std::abs(te->caretRect(9).top - te->caretRect(0).top - lineh) < 0.5
        && std::abs(te->caretRect(9).left - te->caretRect(0).left) < 0.5, "second row below first");
    check(std::abs(te->node->bounds().height() - h0.height()) < 0.5, "min 2 rows: height unchanged");
    f.key(SDLK_UP);
    check(te->getCursorPos() >= 5 && te->getCursorPos() <= 6, fstring("Up keeps x: %d", te->getCursorPos()));
    f.key(SDLK_END);
    checkState(te, "line one\nline 2", 8, 8, "End of first row (before newline)");
    f.key(SDLK_DOWN);
    checkState(te, "line one\nline 2", 15, 15, "Down to shorter row -> end");
    f.key(SDLK_UP);
    checkState(te, "line one\nline 2", 8, 8, "Up returns to preferred x");
    f.key(SDLK_DOWN);
    f.key(SDLK_HOME);
    checkState(te, "line one\nline 2", 9, 9, "Home to row start");
    f.key(SDLK_UP);
    checkState(te, "line one\nline 2", 0, 0, "Up from row start");
    f.key(SDLK_UP);
    checkState(te, "line one\nline 2", 0, 0, "Up on first row");
    f.key(SDLK_END, KMOD_CTRL);
    checkState(te, "line one\nline 2", 15, 15, "Ctrl+End");
    f.key(SDLK_HOME, KMOD_CTRL);
    checkState(te, "line one\nline 2", 0, 0, "Ctrl+Home");
    f.key(SDLK_RIGHT, 0, 8);
    f.key(SDLK_RIGHT);
    checkState(te, "line one\nline 2", 9, 9, "Right over newline");
    f.key(SDLK_LEFT);
    checkState(te, "line one\nline 2", 8, 8, "Left over newline");
    f.key(SDLK_DOWN, KMOD_SHIFT);
    checkState(te, "line one\nline 2", 8, 15, "Shift+Down");
    Rect selbg = te->containerNode()->selectFirst(".text-selection-bg")->bounds();
    check(std::abs(selbg.height() - 2*lineh) < 1, fstring("selection bg spans 2 rows: %.1f", selbg.height()));
    { int nd = f.snapshot("multi-select"); check(nd == 0, fstring("partial redraw == full redraw: %d px differ", nd)); }
    f.key(SDLK_c, KMOD_CTRL);
    char* cb = SDL_GetClipboardText();
    check(cb && std::string(cb) == "\nline 2", std::string("copy w/ newline: ") + esc(cb ? cb : "NULL"));
    if(cb) SDL_free(cb);
    f.key(SDLK_a, KMOD_CTRL);
    checkState(te, "line one\nline 2", 0, 15, "Ctrl+A selects all rows");
    f.key(SDLK_END, KMOD_CTRL);
    SDL_SetClipboardText("a\r\nb\tc\rd");
    f.key(SDLK_v, KMOD_CTRL);
    checkState(te, "line one\nline 2a\nb c\nd", 22, 22, "paste: \\r\\n and \\r -> \\n, tab -> space");
    check(te->numRows() == 4 && te->node->bounds().height() > h0.height() + 1.5*lineh,
        fstring("height grows w/ rows: %d rows, %.1f -> %.1f", te->numRows(), h0.height(), te->node->bounds().height()));
    f.key(SDLK_z, KMOD_CTRL);
    checkState(te, "line one\nline 2", 15, 15, "undo paste");
    check(std::abs(te->node->bounds().height() - h0.height()) < 0.5, "height shrinks to min rows");
    f.key(SDLK_RETURN);
    checkState(te, "line one\nline 2\n", 16, 16, "trailing newline");
    check(te->numRows() == 3 && std::abs(te->caretRect(16).top - te->caretRect(0).top - 2*lineh) < 0.5
        && std::abs(te->caretRect(16).left - te->caretRect(0).left) < 0.5, "cursor on empty last row");
    f.key(SDLK_UP);
    checkState(te, "line one\nline 2\n", 9, 9, "Up from empty last row");
    f.key(SDLK_END, KMOD_CTRL);
    f.key(SDLK_BACKSPACE);
    checkState(te, "line one\nline 2", 15, 15, "Backspace newline");
    // done keys
    f.key(SDLK_RETURN, KMOD_CTRL);
    check(te->text() == "line one\nline 2" && f.nAccept == 1, fstring("Ctrl+Return propagated (accept %d)", f.nAccept));
    f.key(SDLK_ESCAPE);
    check(f.nCancel == 1, fstring("Esc propagated (cancel %d)", f.nCancel));
    // setText keeps newlines, cursor at start
    te->setText("x\ny\nz");
    f.settle();
    checkState(te, "x\ny\nz", 0, 0, "setText w/ newlines");
    // triple click selects line (paragraph)
    te->setText("first line\nsecond line here\nthird");
    f.settle();
    f.focus(te);
    f.clickAt(f.caretPt(te, 15), 3);
    checkState(te, "first line\nsecond line here\nthird", 11, 27, "triple click selects line");
    checkHitTest(f, te, {0, 5, 10, 11, 20, 27, 28, 33}, "hit test");
    f.dragFromTo(f.caretPt(te, 3), f.caretPt(te, 31));
    checkState(te, "first line\nsecond line here\nthird", 3, 31, "drag select across rows");
    // click right of end of row -> end of that row
    Rect wb = te->node->bounds();
    f.clickAt(Point(wb.right - 10, te->caretRect(0).center().y));
    checkState(te, "first line\nsecond line here\nthird", 10, 10, "click past end of row");
    f.clickAt(Point(wb.right - 10, wb.bottom - 3));
    check(te->getCursorPos() == 33 || te->getCursorPos() == 27, fstring("click in bottom padding: %d", te->getCursorPos()));
    check(f.close(), "dialog still open at end");
  }

  // multi-line: soft wrap, growth up to maxRows, vertical scrolling
  {
    section = "multi-line wrap";
    TextEditFixture f(ui, outPath);
    TextEdit* te = createTextEdit(300);
    te->setMultiline(2, 4);
    f.show({te});
    Rect h0 = te->node->bounds();
    real lineh = te->caretRect(0).height();
    f.focus(te);
    std::string para = "The quick brown fox jumps over the lazy dog and keeps running far away";
    f.typeText(para);
    int n = int(para.size());
    int nrows = te->numRows();
    check(nrows >= 2, fstring("long line wraps: %d rows", nrows));
    Rect wb = te->node->bounds();
    std::vector<int> rowstarts;
    real prevtop = te->caretRect(0).top - 1;
    for(int ii = 0; ii <= n; ++ii) {
      Rect cr = te->caretRect(ii);
      if(!check(cr.right <= wb.right && cr.left >= wb.left, fstring("caret %d inside widget horizontally", ii))) break;
      if(cr.top > prevtop + 0.5) { rowstarts.push_back(ii); prevtop = cr.top; }
    }
    check(int(rowstarts.size()) == nrows, fstring("rows from caret positions: %d", int(rowstarts.size())));
    // rows break after spaces (word wrap)
    for(size_t ii = 1; ii < rowstarts.size(); ++ii)
      check(para[rowstarts[ii] - 1] == ' ', fstring("row %d starts after space: %d", int(ii), rowstarts[ii]));
    { int nd = f.snapshot("wrap"); check(nd == 0, fstring("partial redraw == full redraw: %d px differ", nd)); }
    if(rowstarts.size() >= 2) {
      int r1 = rowstarts[1];
      checkHitTest(f, te, {0, r1 - 2, r1, r1 + 1, n}, "hit test wrapped");
      // End on first row stops before the break (the space), not at start of next row
      f.key(SDLK_HOME, KMOD_CTRL);
      f.key(SDLK_END);
      checkState(te, para, r1 - 1, r1 - 1, "End on wrapped row");
      check(te->caretRect(r1 - 1).top < te->caretRect(r1).top, "End caret on first row");
      f.key(SDLK_HOME);
      checkState(te, para, 0, 0, "Home on wrapped row");
      f.key(SDLK_DOWN);
      check(te->getCursorPos() == r1, fstring("Down from row start to next row start: %d", te->getCursorPos()));
      // click past end of wrapped row stays on that row
      f.clickAt(Point(wb.right - 4, te->caretRect(0).center().y));
      check(te->getCursorPos() == r1 - 1, fstring("click past end of wrapped row: %d (row break %d)", te->getCursorPos(), r1));
    }
    // Up from end of text goes through all rows
    f.key(SDLK_END, KMOD_CTRL);
    for(int ii = 1; ii < nrows; ++ii) f.key(SDLK_UP);
    check(te->getCursorPos() < (rowstarts.size() > 1 ? rowstarts[1] : n), fstring("Up x%d from end to first row: %d", nrows - 1, te->getCursorPos()));
    // resize: rewrap
    te->setText((para + " " + para + " " + para).c_str());
    f.settle();
    int n3 = int(te->u32string().size());
    check(te->numRows() > 4, fstring("more rows than maxRows: %d", te->numRows()));
    Rect wb4 = te->node->bounds();
    check(std::abs(wb4.height() - (h0.height() + 2*lineh)) < 1, fstring("height limited to maxRows: %.1f (min %.1f)", wb4.height(), h0.height()));
    f.key(SDLK_END, KMOD_CTRL);
    check(wb4.contains(te->caretRect(n3).center()), "end of text scrolled into view");
    check(!wb4.contains(te->caretRect(0).center()), "start of text scrolled out of view");
    { int nd = f.snapshot("scrolled"); check(nd == 0, fstring("partial redraw == full redraw: %d px differ", nd)); }
    checkHitTest(f, te, {n3, n3 - 5}, "hit test scrolled");
    f.key(SDLK_PAGEUP);
    int r = 0;
    for(; r < te->numRows() && te->caretRect(te->getCursorPos()).top > te->caretRect(0).top + (r + 0.5)*lineh; ++r) {}
    check(r == te->numRows() - 1 - 4, fstring("PageUp moves 4 rows: row %d of %d", r, te->numRows()));
    check(wb4.contains(te->caretRect(te->getCursorPos()).center()), "PageUp scrolls cursor into view");
    f.key(SDLK_PAGEUP, 0, 5);
    check(te->getCursorPos() <= int(para.size()) && wb4.contains(te->caretRect(0).center()), fstring("PageUp to top: %d", te->getCursorPos()));
    f.key(SDLK_PAGEDOWN, KMOD_SHIFT, 10);
    check(te->selectionStart() < te->selectionEnd() && te->getCursorPos() > n3 - int(para.size()), fstring("Shift+PageDown selects to last row: %s", selStr(te).c_str()));
    check(f.close(), "dialog still open at end");
  }

  // public edit actions (undo/redo/cut/copy/paste), onSelectionChanged, and fill mode (maxRows < 0)
  {
    section = "edit actions, fill";
    TextEditFixture f(ui, outPath);
    TextEdit* te = createTextEdit();
    te->setMultiline(2, -1);
    int nSel = 0;
    te->onSelectionChanged = [&](){ ++nSel; };
    // menu w/ edit actions - selection must survive opening menu and clicking item
    Menu* menu = createMenu(Menu::VERT_RIGHT);
    Button* cutItem = menu->addItem("Cut", [te](){ te->cut(); });
    Button* undoItem = menu->addItem("Undo", [te](){ te->undo(); });
    Button* menuBtn = createToolbutton(NULL, "Menu", true);
    menuBtn->setMenu(menu);
    f.show({menuBtn, te});
    Rect wb0 = te->node->bounds();
    real lineh = te->caretRect(0).height();
    check(wb0.height() > 6*lineh, fstring("fills available height: %.1f (line height %.1f)", wb0.height(), lineh));

    f.focus(te);
    nSel = 0;
    f.typeText("abc");  // single text input event
    check(nSel == 1, fstring("onSelectionChanged for typed text: %d", nSel));
    f.key(SDLK_LEFT);
    check(nSel == 2, fstring("onSelectionChanged for cursor move: %d", nSel));
    f.key(SDLK_LEFT, KMOD_SHIFT);
    check(nSel == 3, fstring("onSelectionChanged for selection: %d", nSel));
    te->setCursorPos(3);
    check(nSel == 4, fstring("onSelectionChanged for setCursorPos(): %d", nSel));
    te->setCursorPos(3);
    check(nSel == 4, fstring("no onSelectionChanged if unchanged: %d", nSel));

    SDL_SetClipboardText("prev");
    check(!te->copy(), "copy() w/o selection returns false");
    te->selectAll();
    check(te->copy(), "copy() w/ selection returns true");
    te->cut();
    checkState(te, "", 0, 0, "cut()");
    char* cb = SDL_GetClipboardText();
    check(cb && std::string(cb) == "abc", fstring("cut() sets clipboard: %s", cb ? cb : "(null)"));
    SDL_free(cb);
    te->undo();
    check(te->text() == "abc", "undo() restores cut text: " + te->text());
    te->redo();
    check(te->text() == "", "redo() repeats cut: " + te->text());
    te->paste();
    te->paste();
    checkState(te, "abcabc", 6, 6, "paste() x2");
    te->setCursorPos(0);
    te->copy(true);
    cb = SDL_GetClipboardText();
    check(cb && std::string(cb) == "abcabc", fstring("copy(true) copies all: %s", cb ? cb : "(null)"));
    SDL_free(cb);

    // edit actions from menu: selection preserved while menu is open
    te->setText("one two");
    f.key(SDLK_END, KMOD_CTRL);
    f.key(SDLK_LEFT, KMOD_SHIFT|KMOD_CTRL);
    check(te->selectionStart() == 7 && te->selectionEnd() == 4, "select word: " + selStr(te));
    ui.click(menuBtn);
    f.settle();
    check(menu->isVisible(), "menu open");
    ui.click(cutItem);
    f.settle();
    checkState(te, "one ", 4, 4, "cut from menu");
    ui.click(menuBtn);
    f.settle();
    ui.click(undoItem);
    f.settle();
    check(te->text() == "one two", "undo from menu: " + te->text());
    checkUi("menu clicks");

    // read-only: cut copies only, paste/undo do nothing
    te->editMode = TextEdit::READ_ONLY;
    te->selectAll();
    te->cut();
    check(te->text() == "one two", "cut() read-only doesn't modify: " + te->text());
    te->setCursorPos(0);
    te->paste();
    te->undo();
    check(te->text() == "one two", "paste(), undo() read-only: " + te->text());
    te->editMode = TextEdit::NORMAL;

    // fill mode: height doesn't change w/ number of rows, text scrolls; PageDown moves by visible rows
    std::string lines;
    for(int ii = 0; ii < 60; ++ii) lines += fstring("line %d\n", ii);
    te->setText(lines.c_str());
    f.settle();
    Rect wb1 = te->node->bounds();
    check(std::abs(wb1.height() - wb0.height()) < 0.5, fstring("height unchanged w/ 60 lines: %.1f -> %.1f", wb0.height(), wb1.height()));
    int nvis = int((wb1.height() - 4)/lineh);  // approx.
    f.focus(te);
    te->setCursorPos(0);
    f.key(SDLK_PAGEDOWN);
    int pgrows = std::count(lines.begin(), lines.begin() + te->getCursorPos(), '\n');
    check(std::abs(pgrows - nvis) <= 1, fstring("PageDown moves visible rows: %d (~%d)", pgrows, nvis));
    check(wb1.contains(te->caretRect(te->getCursorPos()).center()), "PageDown keeps cursor in view");
    f.key(SDLK_END, KMOD_CTRL);
    check(wb1.contains(te->caretRect(int(lines.size())).center()), "end of text scrolled into view");
    check(!wb1.contains(te->caretRect(0).center()), "start of text scrolled out of view");
    { int nd = f.snapshot("fill"); check(nd == 0, fstring("partial redraw == full redraw: %d px differ", nd)); }
    // mouse wheel scrolls (3 rows per notch) w/o moving cursor
    auto wheel = [&](Widget* w, int steps) {
      Point p = w->node->bounds().center();
      ui.queueMouse(UiDriver::MOUSE_MOVE, p, 0);
      ui.queueMouse(UiDriver::MOUSE_WHEEL, p, 20, 0, steps);
      f.settle();
    };
    auto topRow = [&](){  // first line w/ caret fully in view
      int r = 0;
      for(size_t ii = 0; ii < lines.size() && te->caretRect(int(ii)).top < wb1.top; ii = lines.find('\n', ii) + 1) ++r;
      return r;
    };
    int cpos = te->getCursorPos();
    int top0 = topRow();
    wheel(te, 2);
    check(topRow() == top0 - 6, fstring("wheel up 2 notches scrolls 6 rows: top row %d -> %d", top0, topRow()));
    check(te->getCursorPos() == cpos, "wheel doesn't move cursor");
    wheel(te, 100);
    check(wb1.contains(te->caretRect(0).center()), "wheel up to start of text");
    wheel(te, -3);
    check(topRow() == 9, fstring("wheel down 3 notches: top row %d", topRow()));
    { int nd = f.snapshot("wheel"); check(nd == 0, fstring("partial redraw == full redraw: %d px differ", nd)); }
    // typing scrolls cursor back into view
    f.typeText("x");
    check(wb1.contains(te->caretRect(te->getCursorPos()).center()), "typing scrolls cursor into view");
    check(f.close(), "dialog still open at end");
  }

  // font change w/o change in vertical metrics (Roboto -> Roboto Mono) must update glyph positions
  {
    section = "font change";
    TextEditFixture f(ui, outPath);
    TextEdit* te = createTextEdit(300);
    f.show({te});
    te->setText("iiiii");
    f.settle();
    real w0 = te->caretRect(5).left - te->caretRect(0).left;
    std::string monoPath = std::string(SCRIBBLE_TEST_PATH) + "/../ugui/example/RobotoMono-Regular.ttf";
    if(check(Painter::loadFont("textedit-test-mono", monoPath.c_str()), "load font " + monoPath)) {
      te->node->setAttribute("font-family", "textedit-test-mono");
      f.settle();
      // 'i' is ~0.25 em in Roboto, 0.6 em in Roboto Mono
      real w1 = te->caretRect(5).left - te->caretRect(0).left;
      check(w1 > 1.8*w0, fstring("caret positions updated for new font: width %.1f -> %.1f", w0, w1));
      f.focus(te);
      f.key(SDLK_HOME);
      f.key(SDLK_END, KMOD_SHIFT);
      { int nd = f.snapshot("font-change"); check(nd == 0, fstring("partial redraw == full redraw: %d px differ", nd)); }
    }
    check(f.close(), "dialog still open at end");
  }

  // automation commands for text edits (as used w/ --automation)
  {
    section = "automation";
    TextEditFixture f(ui);
    TextEdit* te = createTextEdit(300);
    te->setMultiline(2, 5);
    te->node->setXmlId("mltest");
    f.show({te});
    std::vector<std::string> replies;
    ui.replyFn = [&](const std::string& r){ replies.push_back(r); };
    ui.autoDump = false;
    auto runCmd = [&](const std::string& cmd) {
      size_t nr = replies.size();
      ui.queueCommand(cmd + "\n");
      Timestamp tc = mSecSinceEpoch();
      while(replies.size() <= nr && mSecSinceEpoch() - tc < 5000) {
        platformProcessEvents(false);
        Application::layoutAndDraw();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      return replies.size() > nr ? replies[nr] : std::string("(no reply)");
    };
    std::string r = runCmd("type #mltest \"one\\ntwo\"");
    check(r.find("\nok\n") != std::string::npos && te->text() == "one\ntwo", "type w/ \\n: " + esc(te->text()) + " " + esc(r));
    r = runCmd("find #mltest");
    check(r.find(" focused cursor=7") != std::string::npos, "dump shows cursor: " + esc(r));
    r = runCmd("key left shift");
    r = runCmd("find #mltest");
    check(r.find(" sel=7,6") != std::string::npos, "dump shows selection: " + esc(r));
    r = runCmd("tap caret:2");
    check(r.find("\nok\n") != std::string::npos && te->getCursorPos() == 2, fstring("tap caret:2 -> %d %s", te->getCursorPos(), esc(r).c_str()));
    r = runCmd("point caret:99");
    check(r.find("error") != std::string::npos, "caret out of range: " + esc(r));
    r = runCmd("clipboard \"clip\\ntext\"");
    r = runCmd("clipboard");
    check(r.find("\nok\nclip\ntext\n") != std::string::npos, "clipboard get/set: " + esc(r));
    r = runCmd("key v ctrl");
    check(te->text() == "onclip\ntexte\ntwo", "paste from clipboard command: " + esc(te->text()));
    ui.replyFn = NULL;
    ui.autoDump = true;
    check(f.close(), "dialog still open at end");
  }

  checkUi("UiDriver errors");
  Application::uiDriver = NULL;
  TextEdit::defaultMaxLength = prevMaxLength;
  resultStr = details + fstring("textedit tests: %d checks, %d failed (%.1f s)", nchecks, nFailed,
      (mSecSinceEpoch() - t0)/1000.0);
}
