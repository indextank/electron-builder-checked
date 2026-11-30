#pragma once
#include <windows.h>
#include <string>

// Creates the software detection / upgrade panel as a child window.  The panel
// is meant to live inside a tab page of the main window (single-window UI).
// configPath may be empty: the built-in catalogue (compiled into the exe) is used.
// An explicit path is only read (never created) for advanced/test scenarios.
HWND CreateSoftwarePanel(HINSTANCE inst, HWND parent, int x, int y, int width, int height,
                         const std::wstring& configPath);

// Starts the first detection pass (lazy, triggered when the tab is first shown)
// and brings the panel up to date afterwards.
void ActivateSoftwarePanel();

// True while an upgrade is running (used by the main window when closing).
bool IsSoftwarePanelBusy();

// Unloads the panel's engines so the per-session %TEMP% folder can be deleted.
void ShutdownSoftwareEngines();
