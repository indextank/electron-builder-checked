#pragma once

#define IDI_APP          1
#define IDI_GITHUB       2

#define IDR_7ZDLL        101
#define IDR_7ZAEXE       102
#define IDR_LICENSE_7ZIP 103
#define IDR_LICENSE_7ZA  104

#define IDC_INPUT_EDIT   1001
#define IDC_INPUT_BROWSE 1002
#define IDC_OUT_EDIT     1003
#define IDC_OUT_BROWSE   1004
#define IDC_TARGET_EDIT  1005
#define IDC_TARGET_BROWSE 1006
#define IDC_ENGINE_DLL   1007
#define IDC_ENGINE_CLI   1008
#define IDC_DETECT       1009
#define IDC_EXTRACT      1010
#define IDC_APPLY        1011
#define IDC_BACKUP       1012
#define IDC_PROGRESS     1013
#define IDC_STATUS       1014
#define IDC_LOG          1015
#define IDC_FORCE        1016  // unused; kept to avoid renumbering existing control IDs
#define IDC_DELETE_EXTRACTED 1017
#define IDC_SOFTWARE_OPEN    1018  // unused; the software page is a tab now
#define IDC_MAIN_TAB         1019  // main window tab control
#define IDC_PAGE_EXISTING    1020  // tab page: original installer/unpack/apply UI
#define IDC_PAGE_SOFTWARE    1021  // tab page: software detection/upgrade panel
#define IDC_HEADER_BADGES    1022  // tab-row right badge: GitHub icon
#define IDC_FOOTER_AUTHOR    1023  // window footer (bottom-left): "作者：indextank"

// --- software detection / upgrade window --------------------------------
#define IDC_SW_LIST          2001
#define IDC_SW_REFRESH       2002
#define IDC_SW_CONFIGFILE    2003
#define IDC_SW_PATHS_BTN     2004
#define IDC_SW_SHOWIGNORED   2005
#define IDC_SW_CLOSE         2006
#define IDC_SW_STATUS        2007
#define IDC_SW_DETAIL        2008
#define IDC_SW_LOG           2009
#define IDC_SW_PROGRESS      2010
#define IDC_SW_HINT          2011
#define IDC_SW_PATHS_EDIT    2012
#define IDC_SW_PATHS_LABEL   2013
#define IDC_SW_PANEL         2014
#define IDC_SW_AUTOBACKUP    2015  // software toolbar: auto-backup the old version before overwriting
#define IDC_SW_PATHS_RECURSE 2016  // custom detection paths dialog: walk sub-directories
#define IDC_SW_PROXY         2017  // software toolbar: proxy settings dialog
#define IDC_SW_PROXY_SYSTEM  2018  // proxy dialog: use Windows system proxy (default)
#define IDC_SW_PROXY_HTTP    2019  // proxy dialog: explicit HTTP proxy
#define IDC_SW_PROXY_SOCKS   2020  // proxy dialog: explicit SOCKS5 proxy
#define IDC_SW_PROXY_HOST    2021  // proxy dialog: proxy host
#define IDC_SW_PROXY_PORT    2022  // proxy dialog: proxy port
#define IDC_SW_PROXY_USER    2023  // proxy dialog: optional proxy username
#define IDC_SW_PROXY_PASS    2024  // proxy dialog: optional proxy password

#define WM_APP_LOG       (WM_APP + 1)
#define WM_APP_PROGRESS  (WM_APP + 2)
#define WM_APP_DONE      (WM_APP + 3)
#define WM_APP_TARGET    (WM_APP + 4)

#define WM_SW_SNAPSHOT       (WM_APP + 20)
#define WM_SW_UPGRADE_STATE  (WM_APP + 21)
#define WM_SW_UPGRADE_DONE   (WM_APP + 22)
#define WM_SW_LOG            (WM_APP + 23)
#define WM_SW_ASK_CLOSE      (WM_APP + 24)  // worker asks the UI to prompt "close the running app"
