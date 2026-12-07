// GTA3PSPConverter.exe: the converter in a window (Windows), from the reVC
// PSP port's. Pick your GTA III folder and an output folder (or an ISO or CSO file, with the
// EBOOT.PBP that goes in), choose the PSP model and the sound, press
// Convert. The work is conv.cpp's, in a thread of its own; the window
// shows its log and progress.
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <commdlg.h>
#include <string>
#include <vector>

#include "conv.h"
#include "fsutil.h"

namespace {

enum {
	ID_SRC = 100, ID_SRC_BROWSE, ID_DST, ID_DST_BROWSE,
	ID_OUT_FOLDER, ID_OUT_ISO, ID_OUT_CSO, ID_DST_LABEL, ID_EBOOT_LABEL, ID_EBOOT, ID_EBOOT_BROWSE,
	ID_PSP2000, ID_PSP1000, ID_TEXTURES, ID_LOWCOLOURS, ID_AUDIO, ID_MODELS,
	ID_CONVERT, ID_CANCEL, ID_PROGRESS, ID_LOG,
};
enum {
	WM_APP_LINE = WM_APP + 1,	// lParam: std::string* (UTF-8), freed here
	WM_APP_PROGRESS,	// wParam: 0..1000
	WM_APP_DONE,	// wParam: 1 when it worked
};

HWND gWnd, gLog, gProgress;
HFONT gFont;
HANDLE gThread;
volatile LONG gCancel;
bool gClosing;
conv::Options gOpt;
int gDpi = 96;

int S(int v) { return MulDiv(v, gDpi, 96); }

std::wstring
wide(const std::string &s)
{
	if(s.empty())
		return std::wstring();
	int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
	std::wstring w(n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
	return w;
}

std::string
utf8(const std::wstring &w)
{
	if(w.empty())
		return std::string();
	int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s(n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
	return s;
}

std::wstring
text(int id)
{
	HWND h = GetDlgItem(gWnd, id);
	int n = GetWindowTextLengthW(h);
	std::wstring s(n + 1, L'\0');
	GetWindowTextW(h, &s[0], n + 1);
	s.resize(n);
	// (no spaces or quotes around a pasted path)
	while(!s.empty() && (s.back() == L' ' || s.back() == L'"')) s.pop_back();
	while(!s.empty() && (s[0] == L' ' || s[0] == L'"')) s.erase(0, 1);
	return s;
}

bool checked(int id) { return SendDlgItemMessageW(gWnd, id, BM_GETCHECK, 0, 0) == BST_CHECKED; }
int selection(int id) { return (int)SendDlgItemMessageW(gWnd, id, CB_GETCURSEL, 0, 0); }

void
appendLog(const std::wstring &line)
{
	int end = GetWindowTextLengthW(gLog);
	SendMessageW(gLog, EM_SETSEL, end, end);
	std::wstring l = line + L"\r\n";
	SendMessageW(gLog, EM_REPLACESEL, FALSE, (LPARAM)l.c_str());
}

std::wstring
exeFolder(void)
{
	wchar_t path[MAX_PATH * 2];
	DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH * 2);
	std::wstring p(path, n);
	size_t cut = p.find_last_of(L"\\/");
	return cut == std::wstring::npos ? L"." : p.substr(0, cut);
}

// ---- the work, in its thread ----

struct Poster : conv::Listener {
	void line(const std::string &t) override {
		PostMessageW(gWnd, WM_APP_LINE, 0, (LPARAM)new std::string(t));
	}
	void progress(double f) override {
		PostMessageW(gWnd, WM_APP_PROGRESS, (WPARAM)(f * 1000), 0);
	}
	bool cancelled() override {
		return InterlockedCompareExchange(&gCancel, 0, 0) != 0;
	}
};

DWORD WINAPI
work(LPVOID)
{
	Poster p;
	bool ok = false;
	try{
		ok = conv::run(gOpt, p);
	}catch(...){
		p.line("ERROR: the converter stopped unexpectedly");
	}
	PostMessageW(gWnd, WM_APP_DONE, ok ? 1 : 0, 0);
	return 0;
}

void
setRunning(bool running)
{
	static const int inputs[] = { ID_SRC, ID_SRC_BROWSE, ID_DST, ID_DST_BROWSE, ID_PSP2000, ID_PSP1000,
		ID_TEXTURES, ID_LOWCOLOURS, ID_AUDIO, ID_MODELS, ID_CONVERT,
		ID_OUT_FOLDER, ID_OUT_ISO, ID_OUT_CSO, ID_EBOOT, ID_EBOOT_BROWSE };
	for(int id : inputs)
		EnableWindow(GetDlgItem(gWnd, id), !running);
	EnableWindow(GetDlgItem(gWnd, ID_CANCEL), running);
	if(!running){
		// (the EBOOT.PBP is for the images only)
		bool image = !checked(ID_OUT_FOLDER);
		EnableWindow(GetDlgItem(gWnd, ID_EBOOT), image);
		EnableWindow(GetDlgItem(gWnd, ID_EBOOT_BROWSE), image);
	}
}

conv::Output
outputKind(void)
{
	return checked(ID_OUT_ISO) ? conv::OUT_ISO : checked(ID_OUT_CSO) ? conv::OUT_CSO : conv::OUT_FOLDER;
}

// the output's label, and a file name's ending, for the kind chosen
void
outputChanged(void)
{
	conv::Output k = outputKind();
	SetDlgItemTextW(gWnd, ID_DST_LABEL, k == conv::OUT_FOLDER ?
		L"Output folder: a new or empty folder. Its contents go to PSP/GAME/<name>/ with EBOOT.PBP." :
		k == conv::OUT_ISO ? L"ISO file to make (the game with its EBOOT.PBP; Memory Stick: ISO/):" :
		L"CSO file to make (a compressed ISO, smaller, a little slower to load; Memory Stick: ISO/):");
	std::wstring d = text(ID_DST);
	size_t dot = d.find_last_of(L'.'), slash = d.find_last_of(L"\\/");
	bool hasExt = dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash);
	std::wstring ext = hasExt ? d.substr(dot) : L"";
	for(auto &c : ext) c = towlower(c);
	if(!d.empty()){
		if(k == conv::OUT_FOLDER && (ext == L".iso" || ext == L".cso"))
			d = d.substr(0, dot);
		else if(k != conv::OUT_FOLDER){
			if(ext == L".iso" || ext == L".cso") d = d.substr(0, dot);
			d += k == conv::OUT_ISO ? L".iso" : L".cso";
		}
		SetDlgItemTextW(gWnd, ID_DST, d.c_str());
	}
	setRunning(false);
}

// a file to open (EBOOT.PBP) or to save (the ISO or CSO)
void
browseFile(int editId, bool save)
{
	wchar_t path[MAX_PATH * 2];
	std::wstring cur = text(editId);
	wcsncpy(path, cur.c_str(), MAX_PATH * 2 - 1);
	path[MAX_PATH * 2 - 1] = L'\0';
	OPENFILENAMEW of = {};
	of.lStructSize = sizeof(of);
	of.hwndOwner = gWnd;
	of.lpstrFile = path;
	of.nMaxFile = MAX_PATH * 2;
	conv::Output k = outputKind();
	if(save){
		of.lpstrFilter = k == conv::OUT_CSO ? L"CSO files (*.cso)\0*.cso\0" : L"ISO files (*.iso)\0*.iso\0";
		of.lpstrDefExt = k == conv::OUT_CSO ? L"cso" : L"iso";
		of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
		if(!GetSaveFileNameW(&of))
			return;
	}else{
		of.lpstrFilter = L"EBOOT.PBP\0*.PBP\0All files\0*.*\0";
		of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
		if(!GetOpenFileNameW(&of))
			return;
	}
	SetDlgItemTextW(gWnd, editId, path);
}

bool
folderIsEmpty(const std::string &dir)
{
	std::vector<fs::Entry> e;
	return !fs::list(dir, e) || e.empty();
}

void
startConversion(void)
{
	conv::Options o;
	o.src = utf8(text(ID_SRC));
	o.dst = utf8(text(ID_DST));
	o.target = checked(ID_PSP1000) ? conv::PSP_1000 : conv::PSP_2000;
	int t = selection(ID_TEXTURES);
	o.shrink = t == 0 ? 1 : t == 2 ? 4 : 2;
	o.lowColours = checked(ID_LOWCOLOURS);
	int a = selection(ID_AUDIO);
	o.audio = a == 1 ? conv::AUDIO_SFX : a == 2 ? conv::AUDIO_ALL : conv::AUDIO_NONE;
	o.nativeModels = checked(ID_MODELS);
	o.output = outputKind();
	o.eboot = utf8(text(ID_EBOOT));
	o.extras = utf8(exeFolder() + L"\\gamefiles");

	std::string err = conv::checkFolders(o);
	if(!err.empty()){
		MessageBoxW(gWnd, wide(err).c_str(), L"GTA III PSP Converter", MB_OK | MB_ICONWARNING);
		return;
	}
	if(!fs::isDir(o.extras) &&
	   MessageBoxW(gWnd, L"The gamefiles folder isn't next to GTA3PSPConverter.exe. Without it the PSP menus miss their "
		L"button pictures and texts.\n\nConvert anyway?", L"GTA III PSP Converter", MB_YESNO | MB_ICONWARNING) != IDYES)
		return;
	if(o.output != conv::OUT_FOLDER && fs::exists(o.dst) && !fs::isDir(o.dst) &&
	   MessageBoxW(gWnd, L"That file exists already. Replace it?", L"GTA III PSP Converter", MB_YESNO | MB_ICONQUESTION) != IDYES)
		return;
	if(o.output == conv::OUT_FOLDER && fs::isDir(o.dst) && !folderIsEmpty(o.dst) &&
	   MessageBoxW(gWnd, L"The output folder isn't empty. Files with the same names will be replaced.\n\nContinue?",
		L"GTA III PSP Converter", MB_YESNO | MB_ICONQUESTION) != IDYES)
		return;

	gOpt = o;
	InterlockedExchange(&gCancel, 0);
	SetWindowTextW(gLog, L"");
	SendMessageW(gProgress, PBM_SETPOS, 0, 0);
	setRunning(true);
	gThread = CreateThread(nullptr, 0, work, nullptr, 0, nullptr);
	if(gThread == nullptr){
		appendLog(L"ERROR: couldn't start the conversion");
		setRunning(false);
	}
}

void
browse(int editId, const wchar_t *title)
{
	BROWSEINFOW bi = {};
	bi.hwndOwner = gWnd;
	bi.lpszTitle = title;
	bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
	PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
	if(pidl == nullptr)
		return;
	wchar_t path[MAX_PATH];
	if(SHGetPathFromIDListW(pidl, path))
		SetDlgItemTextW(gWnd, editId, path);
	CoTaskMemFree(pidl);
}

// ---- the window ----

HWND
add(const wchar_t *cls, const wchar_t *txt, DWORD style, int x, int y, int w, int h, int id, DWORD exStyle = 0)
{
	HWND c = CreateWindowExW(exStyle, cls, txt, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h),
		gWnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
	SendMessageW(c, WM_SETFONT, (WPARAM)gFont, TRUE);
	return c;
}

void
createControls(void)
{
	const int W = 600, M = 12;
	int y = M;
	add(L"STATIC", L"1. Your GTA III folder (the PC game). It is only read, never changed.", 0, M, y, W, 18, -1);
	y += 20;
	add(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, M, y, W - 100, 24, ID_SRC, WS_EX_CLIENTEDGE);
	add(L"BUTTON", L"Browse...", WS_TABSTOP, M + W - 92, y, 92, 24, ID_SRC_BROWSE);
	y += 34;
	add(L"STATIC", L"2. Output:", 0, M, y + 2, 70, 18, -1);
	add(L"BUTTON", L"Game folder (PSP/GAME)", WS_TABSTOP | WS_GROUP | BS_AUTORADIOBUTTON, M + 72, y, 180, 20, ID_OUT_FOLDER);
	add(L"BUTTON", L"ISO file", BS_AUTORADIOBUTTON, M + 262, y, 100, 20, ID_OUT_ISO);
	add(L"BUTTON", L"CSO file (compressed ISO)", BS_AUTORADIOBUTTON, M + 368, y, 220, 20, ID_OUT_CSO);
	SendDlgItemMessageW(gWnd, ID_OUT_FOLDER, BM_SETCHECK, BST_CHECKED, 0);
	y += 24;
	add(L"STATIC", L"", 0, M, y, W, 18, ID_DST_LABEL);
	y += 20;
	add(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, M, y, W - 100, 24, ID_DST, WS_EX_CLIENTEDGE);
	add(L"BUTTON", L"Browse...", WS_TABSTOP, M + W - 92, y, 92, 24, ID_DST_BROWSE);
	y += 30;
	add(L"STATIC", L"EBOOT.PBP to put in the ISO or CSO (the GTA III PSP game's, for the PSP model below):", 0, M, y, W, 18, ID_EBOOT_LABEL);
	y += 20;
	add(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, M, y, W - 100, 24, ID_EBOOT, WS_EX_CLIENTEDGE);
	add(L"BUTTON", L"Browse...", WS_TABSTOP, M + W - 92, y, 92, 24, ID_EBOOT_BROWSE);
	{
		// (one next to the converter, if there is)
		std::wstring e = exeFolder() + L"\\EBOOT.PBP";
		if(GetFileAttributesW(e.c_str()) != INVALID_FILE_ATTRIBUTES)
			SetDlgItemTextW(gWnd, ID_EBOOT, e.c_str());
	}
	y += 36;

	add(L"BUTTON", L"3. PSP model", BS_GROUPBOX, M, y, W, 76, -1);
	add(L"BUTTON", L"PSP-2000, PSP-3000, PSP Go, PSP Street (E1000)", WS_TABSTOP | WS_GROUP | BS_AUTORADIOBUTTON, M + 12, y + 20, W - 24, 20, ID_PSP2000);
	add(L"BUTTON", L"PSP-1000", BS_AUTORADIOBUTTON, M + 12, y + 44, W - 24, 20, ID_PSP1000);
	y += 88;

	add(L"STATIC", L"Texture size:", 0, M, y + 4, 220, 18, -1);
	HWND tex = add(L"COMBOBOX", L"", WS_TABSTOP | WS_GROUP | CBS_DROPDOWNLIST | WS_VSCROLL, M + 230, y, W - 230, 200, ID_TEXTURES);
	const wchar_t *texItems[] = {
		L"Original size (most memory; above 512 px shrunk to 512)",
		L"2x smaller (128x64 becomes 64x32)",
		L"4x smaller (128x64 becomes 32x16; fonts, menus, HUD, newspapers, radar, weapon icons 2x)",
	};
	for(auto s : texItems) SendMessageW(tex, CB_ADDSTRING, 0, (LPARAM)s);
	SendMessageW(tex, CB_SETCURSEL, 1, 0);
	y += 30;
	add(L"BUTTON", L"World textures with 16 colours: half their memory (people, vehicles, weapons keep 256)",
		WS_TABSTOP | BS_AUTOCHECKBOX, M, y, W, 20, ID_LOWCOLOURS);
	y += 28;
	add(L"STATIC", L"Sound:", 0, M, y + 4, 220, 18, -1);
	HWND au = add(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, M + 230, y, W - 230, 200, ID_AUDIO);
	const wchar_t *auItems[] = {
		L"No sound (copy the audio folder yourself later)",
		L"Sound effects only (audio\\SFX.RAW and SFX.SDT, made SFX.ADP)",
		L"Everything: effects, radio, cutscene music, speech (about 1 GB)",
	};
	for(auto s : auItems) SendMessageW(au, CB_ADDSTRING, 0, (LPARAM)s);
	SendMessageW(au, CB_SETCURSEL, 0, 0);
	y += 34;

	add(L"BUTTON", L"Models ready for the PSP: smaller model files, faster loading (needs a matching EBOOT)", WS_TABSTOP | BS_AUTOCHECKBOX, M, y, W, 20, ID_MODELS);
	SendDlgItemMessageW(gWnd, ID_MODELS, BM_SETCHECK, BST_CHECKED, 0);
	SendDlgItemMessageW(gWnd, ID_PSP2000, BM_SETCHECK, BST_CHECKED, 0);
	y += 32;

	add(L"BUTTON", L"Convert", WS_TABSTOP | BS_DEFPUSHBUTTON, M, y, 120, 28, ID_CONVERT);
	add(L"BUTTON", L"Cancel", WS_TABSTOP, M + 130, y, 100, 28, ID_CANCEL);
	gProgress = add(PROGRESS_CLASSW, L"", 0, M + 240, y + 4, W - 240, 20, ID_PROGRESS);
	SendMessageW(gProgress, PBM_SETRANGE32, 0, 1000);
	y += 38;
	gLog = add(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, M, y, W, 200, ID_LOG, WS_EX_CLIENTEDGE);
	SendMessageW(gLog, EM_SETLIMITTEXT, 0, 0);
	appendLog(L"Converts your own copy of GTA III for the PSP port (re3). No game files come with this program.");
	appendLog(L"Textures are turned into the PSP's format at the size you choose, models\\gta3.img is rebuilt, and the");
	appendLog(L"rest the game needs (anim, data, models, TEXT, txd) is copied, with this port's gamefiles over it.");
	appendLog(L"Animations are made the delta streams the game plays; main.scm is copied as it is.");
	EnableWindow(GetDlgItem(gWnd, ID_CANCEL), FALSE);
	outputChanged();
}

LRESULT CALLBACK
wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	switch(msg){
	case WM_CREATE:
		gWnd = h;
		createControls();
		return 0;
	case WM_COMMAND:
		switch(LOWORD(wp)){
		case ID_SRC_BROWSE: browse(ID_SRC, L"Your GTA III folder (the one with gta3.exe)"); break;
		case ID_DST_BROWSE:
			if(outputKind() == conv::OUT_FOLDER)
				browse(ID_DST, L"The output folder (a new or empty one)");
			else
				browseFile(ID_DST, true);
			break;
		case ID_EBOOT_BROWSE: browseFile(ID_EBOOT, false); break;
		case ID_OUT_FOLDER:
		case ID_OUT_ISO:
		case ID_OUT_CSO:
			if(HIWORD(wp) == BN_CLICKED)
				outputChanged();
			break;
		case ID_PSP1000:
			// (the PSP-1000 has half the memory: 16 colours suggested, still a choice)
			if(HIWORD(wp) == BN_CLICKED)
				SendDlgItemMessageW(gWnd, ID_LOWCOLOURS, BM_SETCHECK, BST_CHECKED, 0);
			break;
		case ID_CONVERT: startConversion(); break;
		case ID_CANCEL:
			if(gThread){
				InterlockedExchange(&gCancel, 1);
				appendLog(L"Cancelling...");
			}
			break;
		}
		return 0;
	case WM_APP_LINE: {
		std::string *s = (std::string*)lp;
		appendLog(wide(*s));
		delete s;
		return 0;
	}
	case WM_APP_PROGRESS:
		SendMessageW(gProgress, PBM_SETPOS, wp, 0);
		return 0;
	case WM_APP_DONE:
		if(gThread){
			WaitForSingleObject(gThread, INFINITE);
			CloseHandle(gThread);
			gThread = nullptr;
		}
		setRunning(false);
		if(gClosing){
			DestroyWindow(h);
			return 0;
		}
		if(wp)
			MessageBoxW(h, L"Done.\n\nCopy everything in the output folder, with EBOOT.PBP, into a folder in PSP/GAME/ "
				L"on the Memory Stick (for example PSP/GAME/GTA3/).", L"GTA III PSP Converter", MB_OK | MB_ICONINFORMATION);
		else if(InterlockedCompareExchange(&gCancel, 0, 0) == 0)
			MessageBoxW(h, L"The conversion stopped: see the log for why.", L"GTA III PSP Converter", MB_OK | MB_ICONERROR);
		return 0;
	case WM_CLOSE:
		if(gThread){
			if(MessageBoxW(h, L"A conversion is running. Stop it and close?", L"GTA III PSP Converter", MB_YESNO | MB_ICONQUESTION) == IDYES){
				gClosing = true;
				InterlockedExchange(&gCancel, 1);
			}
			return 0;
		}
		DestroyWindow(h);
		return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(h, msg, wp, lp);
}

}

int WINAPI
wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show)
{
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
	InitCommonControlsEx(&icc);

	HDC dc = GetDC(nullptr);
	gDpi = GetDeviceCaps(dc, LOGPIXELSY);
	ReleaseDC(nullptr, dc);
	NONCLIENTMETRICSW ncm = {};
	ncm.cbSize = sizeof(ncm);
	if(SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
		gFont = CreateFontIndirectW(&ncm.lfMessageFont);
	else
		gFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = wndProc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
	wc.lpszClassName = L"GTA3PSPConverter";
	wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
	if(wc.hIcon == nullptr)
		wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
	RegisterClassExW(&wc);

	DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
	RECT r = { 0, 0, S(624), S(686) };
	AdjustWindowRect(&r, style, FALSE);
	HWND w = CreateWindowExW(0, wc.lpszClassName, L"GTA III PSP Converter (re3)", style,
		CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
	if(w == nullptr)
		return 1;
	ShowWindow(w, show);
	UpdateWindow(w);

	MSG m;
	while(GetMessageW(&m, nullptr, 0, 0) > 0){
		if(!IsDialogMessageW(w, &m)){
			TranslateMessage(&m);
			DispatchMessageW(&m);
		}
	}
	CoUninitialize();
	return 0;
}
