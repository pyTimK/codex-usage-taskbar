#include "EffectSettingsWindow.h"
#include "Watchdog.h"

#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace {
constexpr wchar_t ClassName[] = L"CodexUsageTaskbar.Native.EffectSettings";
constexpr int IdList = 101, IdProject = 102, IdText = 103, IdShowText = 104, IdNew = 105,
    IdRemove = 106, IdPreview = 107, IdSave = 108, IdSize = 109, IdDuration = 110, IdDelay = 111, IdTheme = 200;
// Codex 26.1021 app-shared CSS: gray-fixed-900, 800, 750, 700,
// gray-fixed-150, and gray-fixed-400. Keep the chrome neutral;
// celebration palettes supply the optional color.
constexpr COLORREF Background = RGB(24, 24, 24), Surface = RGB(33, 33, 33),
    Hover = RGB(40, 40, 40), Selected = RGB(48, 48, 48), Foreground = RGB(223, 223, 223),
    Muted = RGB(143, 143, 143), Border = RGB(61, 61, 61);
COLORREF Accent(size_t theme) {
    auto color = EffectThemes()[theme].colors[0];
    return RGB(static_cast<BYTE>(color.r * 255), static_cast<BYTE>(color.g * 255), static_cast<BYTE>(color.b * 255));
}
std::wstring DurationText(double value) {
    auto text = std::to_wstring(value);
    while (text.ends_with(L'0')) text.pop_back();
    if (text.ends_with(L'.')) text.pop_back();
    return text;
}
}

EffectSettingsWindow::~EffectSettingsWindow() {
    Close();
    for (auto font : {bodyFont_, titleFont_, smallFont_, boldFont_}) if (font) DeleteObject(font);
    if (background_) DeleteObject(background_);
    if (surface_) DeleteObject(surface_);
}

void EffectSettingsWindow::Close() { if (window_) DestroyWindow(window_); }
bool EffectSettingsWindow::Translate(MSG& message) const { return window_ && IsDialogMessageW(window_, &message); }

void EffectSettingsWindow::Show(HWND owner, const std::filesystem::path& home,
    std::function<bool(const ProjectEffect&)> preview, const std::filesystem::path& config) {
    if (window_) { ShowWindow(window_, SW_RESTORE); SetForegroundWindow(window_); return; }
    catalog_ = ReadProjectCatalog(home);
    config_ = config;
    profiles_ = LoadEffectProfiles(config_);
    appearanceDirty_ = false;
    unreadable_ = !profiles_.error.empty();
    preview_ = std::move(preview);
    choices_.clear();
    for (const auto& [id, project] : catalog_.projects) if (!project.name.empty()) choices_.push_back(project);
    std::sort(choices_.begin(), choices_.end(), [](const auto& a, const auto& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor);
    const float dpi = static_cast<float>(owner ? GetDpiForWindow(owner) : 96) / 96;
    scale_ = std::min({dpi > 0 ? dpi : 1, (monitor.rcWork.right - monitor.rcWork.left - 24) / 738.0f,
        (monitor.rcWork.bottom - monitor.rcWork.top - 24) / 718.0f});
    auto font = [&](int size, int weight) { return CreateFontW(-static_cast<int>(std::lround(size * scale_)), 0, 0, 0, weight,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH, L"Segoe UI"); };
    for (auto& item : {&bodyFont_, &titleFont_, &smallFont_, &boldFont_}) { if (*item) DeleteObject(*item); *item = nullptr; }
    bodyFont_ = font(14, FW_NORMAL); titleFont_ = font(27, FW_SEMIBOLD);
    smallFont_ = font(12, FW_NORMAL); boldFont_ = font(14, FW_SEMIBOLD);
    if (!background_) background_ = CreateSolidBrush(Background);
    if (!surface_) surface_ = CreateSolidBrush(Surface);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WindowProc; wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = ClassName; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hbrBackground = background_;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    RECT bounds{0, 0, static_cast<LONG>(std::lround(710 * scale_)), static_cast<LONG>(std::lround(676 * scale_))};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectEx(&bounds, style, FALSE, WS_EX_APPWINDOW | WS_EX_CONTROLPARENT);
    const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    window_ = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_CONTROLPARENT, ClassName, L"Codex completion effects", style,
        monitor.rcWork.left + (monitor.rcWork.right - monitor.rcWork.left - width) / 2,
        monitor.rcWork.top + (monitor.rcWork.bottom - monitor.rcWork.top - height) / 2,
        width, height, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!window_) return;
    BOOL dark = TRUE;
    COLORREF caption = Background, captionText = Foreground, border = Selected;
    DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DwmSetWindowAttribute(window_, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(window_, DWMWA_TEXT_COLOR, &captionText, sizeof(captionText));
    DwmSetWindowAttribute(window_, DWMWA_BORDER_COLOR, &border, sizeof(border));
    ShowWindow(window_, SW_SHOW); SetForegroundWindow(window_); SetFocus(project_);
}

LRESULT CALLBACK EffectSettingsWindow::WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    UiScope scope(UiStage::Effects);
    SetUiMessage(message);
    auto* settings = reinterpret_cast<EffectSettingsWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        settings = static_cast<EffectSettingsWindow*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        settings->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(settings));
    }
    if (!settings) return DefWindowProcW(window, message, wParam, lParam);
    try { return settings->Message(window, message, wParam, lParam); }
    catch (...) { settings->Status(L"That action could not be completed. Your saved settings have been preserved.", true); return 0; }
}

void EffectSettingsWindow::CreateControls() {
    filling_ = true;
    auto control = [&](const wchar_t* type, const wchar_t* label, DWORD style, int x, int y, int width, int height, int id, DWORD extended = 0) {
        HWND child = CreateWindowExW(extended, type, label, WS_CHILD | WS_VISIBLE | style,
            static_cast<int>(x * scale_), static_cast<int>(y * scale_), static_cast<int>(width * scale_), static_cast<int>(height * scale_),
            window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(bodyFont_), TRUE); return child;
    };
    auto label = [&](const wchar_t* text, int x, int y, int width) {
        auto field = control(L"STATIC", text, SS_LEFT, x, y, width, 22, -1);
        SendMessageW(field, WM_SETFONT, reinterpret_cast<WPARAM>(boldFont_), TRUE);
    };
    label(L"Saved projects", 28, 110, 220);
    list_ = control(L"LISTBOX", L"Saved project effects", LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, 28, 138, 220, 270, IdList);
    label(L"&Codex project", 276, 110, 406);
    project_ = control(L"COMBOBOX", L"Codex project", CBS_DROPDOWN | CBS_AUTOHSCROLL | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, 276, 137, 406, 230, IdProject);
    SetWindowTheme(project_, L"", L"");
    SetWindowSubclass(project_, ControlProc, 1, reinterpret_cast<DWORD_PTR>(this));
    COMBOBOXINFO combo{sizeof(combo)};
    if (GetComboBoxInfo(project_, &combo) && combo.hwndList) SetWindowSubclass(combo.hwndList, ControlProc, 2, reinterpret_cast<DWORD_PTR>(this));
    SetWindowSubclass(list_, ControlProc, 2, reinterpret_cast<DWORD_PTR>(this));
    SendMessageW(project_, CB_LIMITTEXT, 160, 0);
    for (const auto& choice : choices_) SendMessageW(project_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(choice.name.c_str()));
    label(L"Your screen &text", 276, 204, 406);
    text_ = control(L"EDIT", L"", ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_TABSTOP, 276, 230, 406, 64, IdText);
    RECT textArea{}; GetClientRect(text_, &textArea);
    InflateRect(&textArea, -static_cast<int>(10 * scale_), -static_cast<int>(7 * scale_));
    SendMessageW(text_, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&textArea));
    SendMessageW(text_, EM_SETLIMITTEXT, 120, 0);
    showText_ = control(L"BUTTON", L"Show large message", BS_AUTOCHECKBOX | WS_TABSTOP, 276, 425, 218, 24, IdShowText);
    SetWindowSubclass(showText_, ControlProc, 1, reinterpret_cast<DWORD_PTR>(this));
    label(L"Text size (px)", 28, 519, 180);
    size_ = control(L"EDIT", std::to_wstring(profiles_.appearance.textSize).c_str(), ES_NUMBER | ES_CENTER | WS_TABSTOP, 28, 546, 196, 30, IdSize);
    SendMessageW(size_, EM_SETLIMITTEXT, 3, 0);
    label(L"Name appears after (s)", 257, 519, 210);
    delay_ = control(L"EDIT", DurationText(profiles_.appearance.textDelaySeconds).c_str(), ES_CENTER | WS_TABSTOP, 257, 546, 196, 30, IdDelay);
    SendMessageW(delay_, EM_SETLIMITTEXT, 8, 0);
    label(L"Text duration (s)", 486, 519, 196);
    duration_ = control(L"EDIT", DurationText(profiles_.appearance.textDurationSeconds).c_str(), ES_CENTER | WS_TABSTOP, 486, 546, 196, 30, IdDuration);
    SendMessageW(duration_, EM_SETLIMITTEXT, 8, 0);
    status_ = control(L"STATIC", L"", SS_LEFT, 28, 600, 654, 22, 0);
    SendMessageW(status_, WM_SETFONT, reinterpret_cast<WPARAM>(smallFont_), TRUE);
    control(L"BUTTON", L"New rule", BS_OWNERDRAW | WS_TABSTOP, 28, 423, 104, 34, IdNew);
    control(L"BUTTON", L"Remove", BS_OWNERDRAW | WS_TABSTOP, 144, 423, 104, 34, IdRemove);
    control(L"BUTTON", L"Preview effect", BS_OWNERDRAW | WS_TABSTOP, 28, 628, 140, 34, IdPreview);
    control(L"BUTTON", L"Save changes", BS_OWNERDRAW | WS_TABSTOP, 532, 628, 150, 34, IdSave);
    for (int i = 0; i < 5; ++i) control(L"BUTTON", EffectThemes()[i].name, BS_OWNERDRAW | WS_TABSTOP,
        276 + i * 83, 354, 74, 56, IdTheme + i);
    SendMessageW(list_, LB_SETITEMHEIGHT, 0, static_cast<LPARAM>(30 * scale_));
    EnableWindow(GetDlgItem(window_, IdSave), !unreadable_);
    EnableWindow(GetDlgItem(window_, IdRemove), !unreadable_);
    RefreshList(-1); NewRule(); appearanceDirty_ = false;
    if (unreadable_) Status(profiles_.error, true);
    else if (!catalog_.error.empty()) Status(catalog_.error, true);
}

void EffectSettingsWindow::Status(const std::wstring& text, bool error) {
    statusError_ = error;
    if (status_) { SetWindowTextW(status_, text.c_str()); InvalidateRect(status_, nullptr, TRUE); }
}

std::wstring EffectSettingsWindow::ControlText(HWND control) const {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    const int count = GetWindowTextW(control, text.data(), static_cast<int>(text.size())); text.resize(count); return text;
}

void EffectSettingsWindow::NewRule() {
    filling_ = true; selected_ = -1; theme_ = 0;
    SendMessageW(list_, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    SetWindowTextW(project_, L""); SetWindowTextW(text_, L"");
    SendMessageW(showText_, BM_SETCHECK, BST_CHECKED, 0);
    filling_ = false; dirty_ = false;
    EnableWindow(GetDlgItem(window_, IdRemove), FALSE);
    RefreshThemes();
    if (!unreadable_) Status(L"Choose a project to create its completion effect.");
    InvalidateRect(window_, nullptr, TRUE);
}

void EffectSettingsWindow::RefreshList(int select) {
    SendMessageW(list_, LB_RESETCONTENT, 0, 0);
    for (const auto& rule : profiles_.rules) {
        const auto current = catalog_.projects.find(rule.projectId);
        const auto& name = current != catalog_.projects.end() ? current->second.name : rule.projectName;
        SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
    }
    if (profiles_.rules.empty()) SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"No saved effects yet"));
    SendMessageW(list_, LB_SETCURSEL, select, 0);
}

void EffectSettingsWindow::SelectRule(int index) {
    if (index < 0 || static_cast<size_t>(index) >= profiles_.rules.size()) return;
    filling_ = true; selected_ = index;
    const auto& rule = profiles_.rules[index]; theme_ = rule.theme;
    const auto current = catalog_.projects.find(rule.projectId);
    SetWindowTextW(project_, (current != catalog_.projects.end() ? current->second.name : rule.projectName).c_str());
    SetWindowTextW(text_, rule.text.c_str());
    SendMessageW(showText_, BM_SETCHECK, rule.showText ? BST_CHECKED : BST_UNCHECKED, 0);
    filling_ = false; dirty_ = false; Status(L"Edit this project's text or colors, then save.");
    EnableWindow(GetDlgItem(window_, IdRemove), !unreadable_);
    RefreshThemes();
    InvalidateRect(window_, nullptr, TRUE);
}

bool EffectSettingsWindow::ReadForm(ProjectEffect& effect) {
    effect = {L"", ControlText(project_), ControlText(text_), theme_, SendMessageW(showText_, BM_GETCHECK, 0, 0) == BST_CHECKED};
    EffectAppearance appearance;
    if (!ReadAppearance(appearance)) return false;
    ApplyEffectAppearance(effect, appearance);
    auto first = effect.projectName.find_first_not_of(L" \t");
    if (first == std::wstring::npos) effect.projectName.clear();
    else effect.projectName = effect.projectName.substr(first, effect.projectName.find_last_not_of(L" \t") - first + 1);
    int matches = 0;
    for (const auto& choice : choices_) if (_wcsicmp(choice.name.c_str(), effect.projectName.c_str()) == 0) {
        effect.projectId = choice.id; ++matches;
    }
    // Keep a saved stable identity through catalog renames or temporary absence.
    if (selected_ >= 0 && _wcsicmp(profiles_.rules[selected_].projectName.c_str(), effect.projectName.c_str()) == 0)
        effect.projectId = profiles_.rules[selected_].projectId;
    if (matches > 1) { Status(L"Several projects use that name. Rename one in Codex so this rule is unambiguous.", true); return false; }
    std::wstring error;
    if (!ValidateProjectEffect(effect, error)) { Status(error, true); return false; }
    return true;
}

bool EffectSettingsWindow::ReadAppearance(EffectAppearance& appearance) {
    const auto sizeText = ControlText(size_);
    if (sizeText.empty() || sizeText.size() > 3 || sizeText.find_first_not_of(L"0123456789") != std::wstring::npos) {
        Status(L"Enter a text size from 48 to 320 pixels.", true); return false;
    }
    appearance.textSize = static_cast<unsigned>(std::stoul(sizeText));
    for (const auto& field : {std::pair{duration_, &appearance.textDurationSeconds}, std::pair{delay_, &appearance.textDelaySeconds}}) {
        const auto value = ControlText(field.first);
        wchar_t* end = nullptr;
        *field.second = std::wcstod(value.c_str(), &end);
        if (value.empty() || value.size() > 8 || value.find_first_not_of(L"0123456789.") != std::wstring::npos ||
            end == value.c_str() || *end != L'\0') {
            Status(field.first == delay_ ? L"Enter a name delay from 0 to 5 seconds." : L"Enter a text duration from 0.5 to 30 seconds.", true); return false;
        }
    }
    std::wstring error;
    if (!ValidateEffectAppearance(appearance, error)) { Status(error, true); return false; }
    return true;
}

bool EffectSettingsWindow::Save() {
    if (unreadable_) { Status(profiles_.error, true); return false; }
    EffectAppearance appearance;
    if (!ReadAppearance(appearance)) return false;
    auto next = profiles_.rules;
    int target = selected_;
    if (dirty_) {
        ProjectEffect rule;
        if (!ReadForm(rule)) return false;
        const auto* duplicate = FindProjectEffect(next, {rule.projectId, rule.projectName});
        if (duplicate) target = static_cast<int>(duplicate - next.data());
        if (target < 0) { target = static_cast<int>(next.size()); next.push_back(rule); }
        else next[target] = rule;
    }
    std::wstring error;
    if (!SaveEffectProfiles(config_, next, error, appearance)) { Status(error, true); return false; }
    profiles_.appearance = appearance;
    for (auto& rule : next) ApplyEffectAppearance(rule, appearance);
    profiles_.rules = std::move(next); appearanceDirty_ = false; RefreshList(target); SelectRule(target);
    Status(L"Saved. Timing and text size now apply to every project."); return true;
}

void EffectSettingsWindow::Remove() {
    if (selected_ < 0 || unreadable_) return;
    auto next = profiles_.rules; next.erase(next.begin() + selected_);
    std::wstring error;
    if (!SaveEffectProfiles(config_, next, error, profiles_.appearance)) { Status(error, true); return; }
    profiles_.rules = std::move(next); RefreshList(-1); NewRule();
    Status(L"Removed. This project will use the default celebration.");
}

bool EffectSettingsWindow::MayDiscard(bool includeAppearance) {
    return !(dirty_ || (includeAppearance && appearanceDirty_)) || MessageBoxW(window_, L"Discard your unsaved changes?", L"Completion effects", MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) == IDOK;
}

void EffectSettingsWindow::RefreshThemes() {
    for (size_t i = 0; i < EffectThemes().size(); ++i) {
        auto name = std::wstring(EffectThemes()[i].name) + (i == theme_ ? L" (selected)" : L"");
        SetWindowTextW(GetDlgItem(window_, IdTheme + static_cast<int>(i)), name.c_str());
        InvalidateRect(GetDlgItem(window_, IdTheme + static_cast<int>(i)), nullptr, TRUE);
    }
}

void EffectSettingsWindow::Paint() {
    PAINTSTRUCT paint{}; HDC dc = BeginPaint(window_, &paint);
    RECT client{}; GetClientRect(window_, &client); FillRect(dc, &client, background_);
    SetBkMode(dc, TRANSPARENT);
    auto draw = [&](const wchar_t* value, int x, int y, int width, int height, HFONT font, COLORREF color) {
        auto old = SelectObject(dc, font); SetTextColor(dc, color);
        RECT r{static_cast<LONG>(x * scale_), static_cast<LONG>(y * scale_), static_cast<LONG>((x + width) * scale_), static_cast<LONG>((y + height) * scale_)};
        DrawTextW(dc, value, -1, &r, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX); SelectObject(dc, old);
    };
    draw(L"Completion effects", 28, 22, 660, 40, titleFont_, Foreground);
    draw(L"Give each Codex project its own colors and a message when a chat finishes.", 28, 67, 660, 30, bodyFont_, Muted);
    draw(L"Choose a project, or type its exact Codex name.", 276, 179, 406, 22, smallFont_, Muted);
    draw(L"Up to 120 characters, across four lines.", 276, 301, 406, 22, smallFont_, Muted);
    draw(L"Color theme", 276, 329, 406, 22, boldFont_, Foreground);
    draw(L"Timing & size · All projects", 28, 482, 654, 24, boldFont_, Foreground);
    draw(L"48–320 px · Auto-fit", 28, 580, 196, 18, smallFont_, Muted);
    draw(L"0–5 s · Default 0.15", 257, 580, 196, 18, smallFont_, Muted);
    draw(L"0.5–30 s · Includes fades", 486, 580, 196, 18, smallFont_, Muted);
    draw(L"LOWER-RIGHT MESSAGE", 276, 450, 205, 18, smallFont_, Muted);
    auto text = ControlText(text_); if (text.empty()) text = L"Your project, finished.";
    auto old = SelectObject(dc, boldFont_); SetTextColor(dc, Accent(theme_));
    RECT textRect{static_cast<LONG>(488 * scale_), static_cast<LONG>(447 * scale_), static_cast<LONG>(682 * scale_), static_cast<LONG>(469 * scale_)};
    DrawTextW(dc, text.c_str(), -1, &textRect, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX); SelectObject(dc, old);
    EndPaint(window_, &paint);
}

void EffectSettingsWindow::DrawButton(const DRAWITEMSTRUCT& draw) {
    const int id = static_cast<int>(draw.CtlID);
    const bool theme = id >= IdTheme && id < IdTheme + 5;
    const bool selected = theme && static_cast<size_t>(id - IdTheme) == theme_;
    const bool pressed = (draw.itemState & ODS_SELECTED) != 0;
    const bool disabled = (draw.itemState & ODS_DISABLED) != 0;
    const bool primary = id == IdSave;
    HBRUSH fill = CreateSolidBrush(primary ? Foreground : selected ? Selected : pressed ? Hover : Surface);
    HPEN pen = CreatePen(PS_SOLID, selected ? 2 : 1, selected ? Foreground : Border);
    auto oldBrush = SelectObject(draw.hDC, fill); auto oldPen = SelectObject(draw.hDC, pen);
    RoundRect(draw.hDC, draw.rcItem.left, draw.rcItem.top, draw.rcItem.right, draw.rcItem.bottom, static_cast<int>(10 * scale_), static_cast<int>(10 * scale_));
    SelectObject(draw.hDC, oldBrush); SelectObject(draw.hDC, oldPen); DeleteObject(fill); DeleteObject(pen);
    RECT label = draw.rcItem;
    if (theme) {
        const auto& colors = EffectThemes()[id - IdTheme].colors;
        for (int i = 0; i < 4; ++i) {
            auto color = colors[i]; HBRUSH swatch = CreateSolidBrush(RGB(static_cast<BYTE>(color.r * 255), static_cast<BYTE>(color.g * 255), static_cast<BYTE>(color.b * 255)));
            auto before = SelectObject(draw.hDC, swatch); auto beforePen = SelectObject(draw.hDC, GetStockObject(NULL_PEN));
            const int x = draw.rcItem.left + static_cast<int>((10 + i * 13) * scale_), y = draw.rcItem.top + static_cast<int>(12 * scale_);
            Ellipse(draw.hDC, x, y, x + static_cast<int>(10 * scale_), y + static_cast<int>(10 * scale_));
            SelectObject(draw.hDC, before); SelectObject(draw.hDC, beforePen); DeleteObject(swatch);
        }
        label.top += static_cast<LONG>(27 * scale_); label.bottom -= static_cast<LONG>(3 * scale_);
    }
    auto oldFont = SelectObject(draw.hDC, theme ? smallFont_ : boldFont_); SetBkMode(draw.hDC, TRANSPARENT);
    SetTextColor(draw.hDC, disabled ? Muted : primary ? Background : Foreground);
    const auto text = theme ? std::wstring(EffectThemes()[id - IdTheme].name) : ControlText(draw.hwndItem);
    DrawTextW(draw.hDC, text.c_str(), -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(draw.hDC, oldFont);
    if (draw.itemState & ODS_FOCUS) { RECT focus = draw.rcItem; InflateRect(&focus, -4, -4); DrawFocusRect(draw.hDC, &focus); }
}

void EffectSettingsWindow::DrawChoice(const DRAWITEMSTRUCT& draw) {
    if (draw.itemID == static_cast<UINT>(-1)) return;
    const bool selected = (draw.itemState & ODS_SELECTED) != 0;
    HBRUSH brush = CreateSolidBrush(selected ? Selected : Surface);
    FillRect(draw.hDC, &draw.rcItem, brush); DeleteObject(brush);
    const UINT lengthMessage = draw.CtlType == ODT_LISTBOX ? LB_GETTEXTLEN : CB_GETLBTEXTLEN;
    const UINT textMessage = draw.CtlType == ODT_LISTBOX ? LB_GETTEXT : CB_GETLBTEXT;
    const auto length = SendMessageW(draw.hwndItem, lengthMessage, draw.itemID, 0);
    if (length < 0) return;
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    SendMessageW(draw.hwndItem, textMessage, draw.itemID, reinterpret_cast<LPARAM>(text.data()));
    SetBkMode(draw.hDC, TRANSPARENT); SetTextColor(draw.hDC, Foreground);
    auto old = SelectObject(draw.hDC, bodyFont_);
    RECT label = draw.rcItem; label.left += static_cast<LONG>(10 * scale_); label.right -= static_cast<LONG>(8 * scale_);
    DrawTextW(draw.hDC, text.c_str(), -1, &label, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (draw.itemState & ODS_FOCUS) { RECT focus = draw.rcItem; InflateRect(&focus, -2, -2); DrawFocusRect(draw.hDC, &focus); }
    SelectObject(draw.hDC, old);
}

void EffectSettingsWindow::DrawControl(HWND control, HDC dc) {
    RECT bounds{}; GetClientRect(control, &bounds);
    const bool checkbox = GetDlgCtrlID(control) == IdShowText;
    if (checkbox) {
        FillRect(dc, &bounds, background_);
        const bool checked = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
        HBRUSH fill = CreateSolidBrush(checked ? Foreground : Surface);
        HPEN edge = CreatePen(PS_SOLID, 1, Border);
        auto oldFill = SelectObject(dc, fill); auto oldPen = SelectObject(dc, edge);
        const int size = static_cast<int>(16 * scale_), top = (bounds.bottom - size) / 2;
        RoundRect(dc, 0, top, size, top + size, static_cast<int>(4 * scale_), static_cast<int>(4 * scale_));
        SelectObject(dc, oldFill); SelectObject(dc, oldPen); DeleteObject(fill); DeleteObject(edge);
        if (checked) {
            HPEN check = CreatePen(PS_SOLID, std::max(1, static_cast<int>(2 * scale_)), Background);
            oldPen = SelectObject(dc, check);
            MoveToEx(dc, static_cast<int>(4 * scale_), top + size / 2, nullptr);
            LineTo(dc, static_cast<int>(7 * scale_), top + static_cast<int>(11 * scale_));
            LineTo(dc, static_cast<int>(13 * scale_), top + static_cast<int>(5 * scale_));
            SelectObject(dc, oldPen); DeleteObject(check);
        }
        auto oldFont = SelectObject(dc, bodyFont_); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, Foreground);
        bounds.left = static_cast<LONG>(25 * scale_);
        const auto label = ControlText(control);
        DrawTextW(dc, label.c_str(), -1, &bounds, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (GetFocus() == control) DrawFocusRect(dc, &bounds);
        SelectObject(dc, oldFont);
    } else {
        RECT arrow = bounds; arrow.left = std::max(0L, bounds.right - static_cast<LONG>(22 * scale_));
        FillRect(dc, &arrow, surface_);
        const int centerX = (arrow.left + arrow.right) / 2, centerY = (arrow.top + arrow.bottom) / 2;
        const int wing = std::max(3, static_cast<int>(4 * scale_));
        HPEN pen = CreatePen(PS_SOLID, 1, Foreground); auto old = SelectObject(dc, pen);
        MoveToEx(dc, centerX - wing, centerY - 2, nullptr); LineTo(dc, centerX, centerY + 2); LineTo(dc, centerX + wing, centerY - 2);
        SelectObject(dc, old); DeleteObject(pen);
        HBRUSH border = CreateSolidBrush(Border); FrameRect(dc, &bounds, border); DeleteObject(border);
    }
}

void EffectSettingsWindow::DrawScrollBar(HWND control) {
    SCROLLBARINFO info{sizeof(info)};
    if (!GetScrollBarInfo(control, OBJID_VSCROLL, &info) || (info.rgstate[0] & STATE_SYSTEM_INVISIBLE)) return;
    RECT window{}; GetWindowRect(control, &window);
    RECT bar = info.rcScrollBar; OffsetRect(&bar, -window.left, -window.top);
    HDC dc = GetWindowDC(control); FillRect(dc, &bar, surface_);
    RECT thumb{bar.left + 4, bar.top + info.xyThumbTop, bar.right - 4, bar.top + info.xyThumbBottom};
    HBRUSH fill = CreateSolidBrush(RGB(93, 93, 93)); auto oldFill = SelectObject(dc, fill);
    auto oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, thumb.left, thumb.top, thumb.right, thumb.bottom, 6, 6);
    SelectObject(dc, oldFill); SelectObject(dc, oldPen); DeleteObject(fill);
    ReleaseDC(control, dc);
}

LRESULT CALLBACK EffectSettingsWindow::ControlProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclass, DWORD_PTR data) {
    auto* settings = reinterpret_cast<EffectSettingsWindow*>(data);
    if (subclass == 2) {
        const auto result = DefSubclassProc(window, message, wParam, lParam);
        if (message == WM_NCPAINT || message == WM_PAINT || message == WM_NCMOUSEMOVE ||
            message == WM_NCLBUTTONUP || message == WM_VSCROLL) settings->DrawScrollBar(window);
        if (message == WM_NCDESTROY) RemoveWindowSubclass(window, ControlProc, subclass);
        return result;
    }
    const bool checkbox = GetDlgCtrlID(window) == IdShowText;
    if ((message == WM_PAINT || message == WM_PRINTCLIENT) && checkbox) {
        PAINTSTRUCT paint{};
        HDC dc = message == WM_PAINT ? BeginPaint(window, &paint) : reinterpret_cast<HDC>(wParam);
        settings->DrawControl(window, dc);
        if (message == WM_PAINT) EndPaint(window, &paint);
        return 0;
    }
    const auto result = DefSubclassProc(window, message, wParam, lParam);
    if (message == WM_NCPAINT && !checkbox) {
        RECT bounds{}; GetWindowRect(window, &bounds); OffsetRect(&bounds, -bounds.left, -bounds.top);
        HDC dc = GetWindowDC(window); HBRUSH border = CreateSolidBrush(Border);
        FrameRect(dc, &bounds, border); InflateRect(&bounds, -1, -1); FrameRect(dc, &bounds, border);
        DeleteObject(border); ReleaseDC(window, dc);
    }
    if (message == WM_PAINT && !checkbox) {
        HDC dc = GetDC(window); settings->DrawControl(window, dc); ReleaseDC(window, dc);
    } else if (message == BM_SETCHECK || message == WM_SETFOCUS || message == WM_KILLFOCUS) InvalidateRect(window, nullptr, TRUE);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, ControlProc, subclass);
    return result;
}

LRESULT EffectSettingsWindow::Message(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: CreateControls(); return 0;
    case WM_PAINT: Paint(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_DRAWITEM: {
        const auto& draw = *reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (draw.CtlType == ODT_LISTBOX || draw.CtlType == ODT_COMBOBOX) DrawChoice(draw); else DrawButton(draw);
        return TRUE;
    }
    case WM_MEASUREITEM:
        reinterpret_cast<MEASUREITEMSTRUCT*>(lParam)->itemHeight = static_cast<UINT>(28 * scale_); return TRUE;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wParam); SetTextColor(dc, Foreground); SetBkColor(dc, Surface);
        return reinterpret_cast<LRESULT>(surface_);
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC dc = reinterpret_cast<HDC>(wParam); SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, reinterpret_cast<HWND>(lParam) == status_ ? (statusError_ ? RGB(255, 145, 137) : Muted) : Foreground);
        SetBkColor(dc, Background);
        return reinterpret_cast<LRESULT>(background_);
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam), code = HIWORD(wParam);
        if (filling_) return 0;
        if (id == IDCANCEL) { SendMessageW(window, WM_CLOSE, 0, 0); return 0; }
        if (id == IdList && code == LBN_SELCHANGE) {
            const int index = static_cast<int>(SendMessageW(list_, LB_GETCURSEL, 0, 0));
            if (MayDiscard()) SelectRule(index); else SendMessageW(list_, LB_SETCURSEL, selected_, 0);
        } else if (id == IdNew && MayDiscard()) NewRule();
        else if (id == IdSave) Save();
        else if (id == IdRemove) Remove();
        else if (id == IdPreview) {
            ProjectEffect effect;
            if (ReadForm(effect) && preview_) {
                if (preview_(effect)) Status(dirty_ || appearanceDirty_ ? L"Previewing. Save changes to apply your edits." : L"Previewing the saved effect.");
                else Status(L"The preview could not start. Please try again.", true);
            }
        }
        else if (id >= IdTheme && id < IdTheme + 5) {
            theme_ = static_cast<size_t>(id - IdTheme); dirty_ = true; RefreshThemes();
            Status(L"Unsaved changes. Preview now, or save this project."); InvalidateRect(window_, nullptr, TRUE);
        }
        else if ((id == IdSize || id == IdDuration || id == IdDelay) && code == EN_CHANGE) {
            appearanceDirty_ = true;
            Status(L"Unsaved timing or size. Save changes to apply to all projects.");
        }
        else if (id == IdShowText || (id == IdText && code == EN_CHANGE) || (id == IdProject && code == CBN_EDITCHANGE)) {
            if (id == IdProject && selected_ >= 0 && ControlText(project_) != profiles_.rules[selected_].projectName) {
                selected_ = -1; SendMessageW(list_, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
                EnableWindow(GetDlgItem(window_, IdRemove), FALSE);
            }
            dirty_ = true; Status(L"Unsaved changes. Preview now, or save this project."); InvalidateRect(window_, nullptr, TRUE);
        } else if (id == IdProject && code == CBN_DROPDOWN) {
            previousProject_ = ControlText(project_);
        } else if (id == IdProject && code == CBN_SELCHANGE) {
            const auto index = SendMessageW(project_, CB_GETCURSEL, 0, 0);
            if (index >= 0 && static_cast<size_t>(index) < choices_.size()) {
                const auto& choice = choices_[static_cast<size_t>(index)];
                if (dirty_ && previousProject_ != choice.name && !MayDiscard()) {
                    filling_ = true; SetWindowTextW(project_, previousProject_.c_str()); filling_ = false; return 0;
                }
                if (const auto* rule = FindProjectEffect(profiles_.rules, choice)) {
                    const int selected = static_cast<int>(rule - profiles_.rules.data());
                    RefreshList(selected); SelectRule(selected);
                } else {
                    filling_ = true; selected_ = -1;
                    EnableWindow(GetDlgItem(window_, IdRemove), FALSE);
                    SendMessageW(list_, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
                    SetWindowTextW(project_, choice.name.c_str());
                    SetWindowTextW(text_, (choice.name + L" finished").c_str());
                    filling_ = false; dirty_ = true;
                    Status(L"Unsaved changes. Preview now, or save this project.");
                    InvalidateRect(window_, nullptr, TRUE);
                }
            }
        }
        return 0;
    }
    case WM_CLOSE: if (MayDiscard(true)) DestroyWindow(window); return 0;
    case WM_NCDESTROY: window_ = nullptr; list_ = project_ = text_ = showText_ = size_ = duration_ = delay_ = status_ = nullptr; return DefWindowProcW(window, message, wParam, lParam);
    }
    return DefWindowProcW(window, message, wParam, lParam);
}
