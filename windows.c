#ifdef _WIN32
// Windows：WebView2。命令和事件的格式见 bridge.h，全部在主线程上。
//
// 控制器要异步建立，在此之前到达的命令先排队。网页的寿命由 MoonBit 一侧决定：界面里的位置
// （一个子窗口）销毁时，网页移到看不见的停放窗口里，再次显示时移回来。
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <commctrl.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "bridge.h"
#include "third_party/webview2/WebView2.h"

#pragma comment(lib, "advapi32")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "ole32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")

typedef HWND (*gpui_view_create_fn)(HWND parent, const char *id, const char *params_json, const char *channel);
typedef void (*gpui_view_update_fn)(HWND view, const char *params_json);
extern void gpui_host_view_register_factory(const char *kind, gpui_view_create_fn create, gpui_view_update_fn update);
// 它在框架的宿主包里，应用的单元测试不链接宿主包，那时换成空的，否则会报找不到符号
void moonbow_webview_no_host(const char *kind, gpui_view_create_fn create, gpui_view_update_fn update) {}
#pragma comment(linker, "/alternatename:gpui_host_view_register_factory=moonbow_webview_no_host")

#define KIND "xlz-star/moonbow_webview"
#define MAX_FIELDS 64
#define NO_RUNTIME "没有安装 WebView2 运行时"

// ---- 文字 ----

static void *allocate(size_t size) {
  void *out = calloc(1, size ? size : 1);
  if (!out) abort();
  return out;
}

static wchar_t *widen_n(const char *text, size_t size) {
  int n = size ? MultiByteToWideChar(CP_UTF8, 0, text, (int)size, NULL, 0) : 0;
  wchar_t *out = allocate(((size_t)n + 1) * sizeof(wchar_t));
  if (n) MultiByteToWideChar(CP_UTF8, 0, text, (int)size, out, n);
  return out;
}

static char *narrow(const wchar_t *text) {
  int n = text ? WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL) : 0;
  char *out = allocate((size_t)n + 1);
  if (n) WideCharToMultiByte(CP_UTF8, 0, text, -1, out, n, NULL, NULL);
  return out;
}

// 取走 WebView2 分配的文字。
static char *take(wchar_t *text) {
  char *out = narrow(text);
  CoTaskMemFree(text);
  return out;
}

static void emit(int count, const char *const *texts) {
  moonbow_webview_field *fields = allocate((size_t)count * sizeof(*fields));
  for (int i = 0; i < count; i++) fields[i] = (moonbow_webview_field){texts[i], strlen(texts[i])};
  moonbow_webview_emit(fields, count);
  free(fields);
}
#define EMIT(...) emit((int)(sizeof((const char *[]){__VA_ARGS__}) / sizeof(char *)), (const char *[]){__VA_ARGS__})

// ---- 网页 ----

typedef struct Command {
  struct Command *next;
  size_t size;
  uint8_t data[];
} Command;

typedef struct Page {
  struct Page *next;
  char id[16];
  ICoreWebView2Controller *controller;
  ICoreWebView2 *web;
  HWND slot;
  Command *first, **last;
  int ready, script, debug, asks;
  char color[16];
  wchar_t *agent;
  wchar_t **channels;
  int channel_count;
  // 应用自己发起、还没轮到放行的加载
  int own;
  int started;
  UINT64 navigation;
  int progress, loading;
} Page;

static Page *pages;
static ICoreWebView2Environment *environment;
static int environment_wanted;
static wchar_t *data_dir;
static HWND parking;

static Page *find_page(const char *id) {
  for (Page *page = pages; page; page = page->next) if (!strcmp(page->id, id)) return page;
  return NULL;
}

static Page *add_page(const char *id) {
  Page *page = allocate(sizeof(*page));
  snprintf(page->id, sizeof(page->id), "%s", id);
  page->last = &page->first;
  page->script = 1;
  page->next = pages;
  pages = page;
  return page;
}

static void run(Page *page, const uint8_t *data, size_t size);
static void start(Page *page);
static void show(Page *page);

// ---- 回调对象 ----
// WebView2 的回调接口都是 IUnknown 加一个 Invoke，参数最多两个，都不超过一个指针大，x64 上可以共用
// 一份实现。回调按编号找网页，网页已经释放时什么也不做。

typedef struct Handler Handler;
typedef HRESULT (*Callback)(Handler *self, Page *page, void *a, void *b);

typedef struct {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(Handler *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(Handler *);
  ULONG(STDMETHODCALLTYPE *Release)(Handler *);
  HRESULT(STDMETHODCALLTYPE *Invoke)(Handler *, void *, void *);
} HandlerTable;

struct Handler {
  const HandlerTable *table;
  LONG references;
  const IID *iid;
  Callback callback;
  char page[16];
  char call[16];
};

static HRESULT STDMETHODCALLTYPE handler_query(Handler *self, REFIID iid, void **out) {
  if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, self->iid)) {
    *out = self;
    InterlockedIncrement(&self->references);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE handler_add(Handler *self) { return (ULONG)InterlockedIncrement(&self->references); }

static ULONG STDMETHODCALLTYPE handler_release(Handler *self) {
  LONG left = InterlockedDecrement(&self->references);
  if (!left) free(self);
  return (ULONG)left;
}

static HRESULT STDMETHODCALLTYPE handler_invoke(Handler *self, void *a, void *b) {
  Page *page = self->page[0] ? find_page(self->page) : NULL;
  if (self->page[0] && !page) return S_OK;
  return self->callback(self, page, a, b);
}

static const HandlerTable handler_table = {handler_query, handler_add, handler_release, handler_invoke};

// 返回的对象交给一次调用，用完要 Release。
static Handler *handler(const IID *iid, const char *page, const char *call, Callback callback) {
  Handler *out = allocate(sizeof(*out));
  out->table = &handler_table;
  out->references = 1;
  out->iid = iid;
  out->callback = callback;
  snprintf(out->page, sizeof(out->page), "%s", page);
  snprintf(out->call, sizeof(out->call), "%s", call);
  return out;
}

// 完成回调的第一个参数是 HRESULT，占寄存器的低 32 位。
static HRESULT status_of(void *a) { return (HRESULT)(LONG)(LONG_PTR)a; }

// ---- 状态 ----

static void emit_state(Page *page) {
  wchar_t *raw = NULL;
  BOOL back = FALSE, forward = FALSE;
  char progress[16];
  ICoreWebView2_get_Source(page->web, &raw);
  char *url = take(raw);
  raw = NULL;
  ICoreWebView2_get_DocumentTitle(page->web, &raw);
  char *title = take(raw);
  ICoreWebView2_get_CanGoBack(page->web, &back);
  ICoreWebView2_get_CanGoForward(page->web, &forward);
  snprintf(progress, sizeof(progress), "%d", page->progress);
  EMIT("state", page->id, url, title, progress, back ? "1" : "0", forward ? "1" : "0", page->loading ? "1" : "0");
  free(url);
  free(title);
}

static HRESULT on_changed(Handler *self, Page *page, void *a, void *b) {
  emit_state(page);
  return S_OK;
}

static HRESULT on_content(Handler *self, Page *page, void *a, void *b) {
  if (page->loading) page->progress = 50;
  emit_state(page);
  return S_OK;
}

// ---- 跳转 ----

static int allowed(Page *page, const char *url) {
  return page->asks ? moonbow_webview_ask(atoi(page->id), url) : moonbow_webview_loadable(url);
}

static HRESULT on_starting(Handler *self, Page *page, void *a, void *b) {
  ICoreWebView2NavigationStartingEventArgs *args = b;
  ICoreWebView2NavigationStartingEventArgs3 *kinds = NULL;
  COREWEBVIEW2_NAVIGATION_KIND kind = COREWEBVIEW2_NAVIGATION_KIND_NEW_DOCUMENT;
  BOOL redirected = FALSE;
  UINT64 id = 0;
  wchar_t *raw = NULL;
  ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &raw);
  ICoreWebView2NavigationStartingEventArgs_get_IsRedirected(args, &redirected);
  ICoreWebView2NavigationStartingEventArgs_get_NavigationId(args, &id);
  if (SUCCEEDED(ICoreWebView2NavigationStartingEventArgs_QueryInterface(
          args, &IID_ICoreWebView2NavigationStartingEventArgs3, (void **)&kinds))) {
    ICoreWebView2NavigationStartingEventArgs3_get_NavigationKind(kinds, &kind);
    ICoreWebView2NavigationStartingEventArgs3_Release(kinds);
  }
  char *url = take(raw);
  int allow = 1;
  if (!redirected && page->own > 0) page->own--;
  else if (kind == COREWEBVIEW2_NAVIGATION_KIND_NEW_DOCUMENT) allow = allowed(page, url);
  if (!allow) {
    ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
  } else if (!page->started || page->navigation != id) {
    page->started = 1;
    page->navigation = id;
    page->loading = 1;
    page->progress = 0;
    EMIT("start", page->id, url);
    emit_state(page);
  }
  free(url);
  return S_OK;
}

static const char *error_text(COREWEBVIEW2_WEB_ERROR_STATUS status) {
  switch (status) {
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_COMMON_NAME_IS_INCORRECT: return "证书的域名不符";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_EXPIRED: return "证书已过期";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CLIENT_CERTIFICATE_CONTAINS_ERRORS: return "客户端证书有误";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_REVOKED: return "证书已吊销";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_IS_INVALID: return "证书无效";
    case COREWEBVIEW2_WEB_ERROR_STATUS_SERVER_UNREACHABLE: return "服务器不可达";
    case COREWEBVIEW2_WEB_ERROR_STATUS_TIMEOUT: return "连接超时";
    case COREWEBVIEW2_WEB_ERROR_STATUS_ERROR_HTTP_INVALID_SERVER_RESPONSE: return "服务器的响应无效";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_ABORTED: return "连接中断";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_RESET: return "连接被重置";
    case COREWEBVIEW2_WEB_ERROR_STATUS_DISCONNECTED: return "没有网络连接";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CANNOT_CONNECT: return "无法连接服务器";
    case COREWEBVIEW2_WEB_ERROR_STATUS_HOST_NAME_NOT_RESOLVED: return "找不到主机";
    case COREWEBVIEW2_WEB_ERROR_STATUS_REDIRECT_FAILED: return "重定向失败";
    default: return "加载失败";
  }
}

static HRESULT on_completed(Handler *self, Page *page, void *a, void *b) {
  ICoreWebView2NavigationCompletedEventArgs *args = b;
  ICoreWebView2NavigationCompletedEventArgs2 *more = NULL;
  COREWEBVIEW2_WEB_ERROR_STATUS error = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
  BOOL success = FALSE;
  UINT64 id = 0;
  int status = 0;
  wchar_t *raw = NULL;
  ICoreWebView2NavigationCompletedEventArgs_get_IsSuccess(args, &success);
  ICoreWebView2NavigationCompletedEventArgs_get_WebErrorStatus(args, &error);
  ICoreWebView2NavigationCompletedEventArgs_get_NavigationId(args, &id);
  // 被应用拦下，或者被新的加载顶掉
  if (!page->started || id != page->navigation) return S_OK;
  if (SUCCEEDED(ICoreWebView2NavigationCompletedEventArgs_QueryInterface(
          args, &IID_ICoreWebView2NavigationCompletedEventArgs2, (void **)&more))) {
    ICoreWebView2NavigationCompletedEventArgs2_get_HttpStatusCode(more, &status);
    ICoreWebView2NavigationCompletedEventArgs2_Release(more);
  }
  page->started = 0;
  page->own = 0;
  page->loading = 0;
  page->progress = 100;
  ICoreWebView2_get_Source(page->web, &raw);
  char *url = take(raw);
  if (status >= 400) {
    char code[16];
    snprintf(code, sizeof(code), "%d", status);
    EMIT("http", page->id, url, code);
  }
  if (success || status >= 400) {
    EMIT("finish", page->id, url);
  } else if (error != COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) {
    char code[16];
    snprintf(code, sizeof(code), "%d", (int)error);
    EMIT("fail", page->id, url, code, error_text(error));
  }
  free(url);
  emit_state(page);
  return S_OK;
}

// window.open 和 target=_blank 在当前页打开。
static HRESULT on_window(Handler *self, Page *page, void *a, void *b) {
  ICoreWebView2NewWindowRequestedEventArgs *args = b;
  wchar_t *raw = NULL;
  ICoreWebView2NewWindowRequestedEventArgs_put_Handled(args, TRUE);
  ICoreWebView2NewWindowRequestedEventArgs_get_Uri(args, &raw);
  char *url = take(raw);
  if (url[0] && allowed(page, url)) {
    wchar_t *wide = widen_n(url, strlen(url));
    page->own++;
    ICoreWebView2_Navigate(page->web, wide);
    free(wide);
  }
  free(url);
  return S_OK;
}

// ---- 网页发来的消息 ----

// 注入的脚本发来“名字\n文字”。网页也能直接调用 chrome.webview.postMessage，名字不对的不收。
static HRESULT on_message(Handler *self, Page *page, void *a, void *b) {
  wchar_t *raw = NULL;
  if (FAILED(ICoreWebView2WebMessageReceivedEventArgs_TryGetWebMessageAsString(
          (ICoreWebView2WebMessageReceivedEventArgs *)b, &raw)) || !raw) return S_OK;
  wchar_t *split = wcschr(raw, L'\n');
  if (split) {
    *split = 0;
    for (int i = 0; i < page->channel_count; i++) {
      if (wcscmp(page->channels[i], raw)) continue;
      char *name = narrow(raw), *text = narrow(split + 1);
      EMIT("message", page->id, name, text);
      free(name);
      free(text);
      break;
    }
  }
  CoTaskMemFree(raw);
  return S_OK;
}

static wchar_t *injected(Page *page) {
  static const wchar_t head[] = L"(()=>{const w=window.chrome&&window.chrome.webview;if(!w||window.top!==window)return;"
                                L"for(const n of [";
  static const wchar_t tail[] = L"])window[n]={postMessage:m=>w.postMessage(n+'\\n'+m)}})()";
  size_t size = wcslen(head) + wcslen(tail) + 1;
  for (int i = 0; i < page->channel_count; i++) size += wcslen(page->channels[i]) + 3;
  wchar_t *out = allocate(size * sizeof(wchar_t));
  wcscpy_s(out, size, head);
  for (int i = 0; i < page->channel_count; i++) {
    wcscat_s(out, size, L"'");
    wcscat_s(out, size, page->channels[i]);
    wcscat_s(out, size, L"',");
  }
  wcscat_s(out, size, tail);
  return out;
}

// ---- 进程退出 ----

static void drop(Page *page) {
  if (page->controller) {
    ICoreWebView2Controller_Close(page->controller);
    ICoreWebView2Controller_Release(page->controller);
  }
  if (page->web) ICoreWebView2_Release(page->web);
  page->controller = NULL;
  page->web = NULL;
  page->ready = page->started = page->own = page->loading = 0;
}

static HRESULT on_failed(Handler *self, Page *page, void *a, void *b) {
  COREWEBVIEW2_PROCESS_FAILED_KIND kind;
  if (FAILED(ICoreWebView2ProcessFailedEventArgs_get_ProcessFailedKind((ICoreWebView2ProcessFailedEventArgs *)b, &kind))) {
    return S_OK;
  }
  if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) {
    page->started = page->own = page->loading = 0;
    EMIT("crash", page->id);
  } else if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
    // 整个浏览器都没了，所有网页要重新建立。这个回调每个网页各来一次
    if (environment) ICoreWebView2Environment_Release(environment);
    environment = NULL;
    environment_wanted = 0;
    drop(page);
    EMIT("crash", page->id);
    start(page);
  }
  return S_OK;
}

// ---- 建立 ----

static void flush(Page *page) {
  page->ready = 1;
  while (page->ready && page->first) {
    Command *command = page->first;
    page->first = command->next;
    if (!page->first) page->last = &page->first;
    run(page, command->data, command->size);
    free(command);
  }
}

static HRESULT on_injected(Handler *self, Page *page, void *a, void *b) {
  flush(page);
  return S_OK;
}

#define LISTEN(name, type, callback)                                                                     \
  do {                                                                                                   \
    Handler *h = handler(&IID_ICoreWebView2##type##EventHandler, page->id, "", callback);                 \
    ICoreWebView2_add_##name(page->web, (ICoreWebView2##type##EventHandler *)h, &token);                 \
    handler_release(h);                                                                                  \
  } while (0)

static HRESULT on_controller(Handler *self, Page *page, void *a, void *b) {
  ICoreWebView2Controller *controller = b;
  if (FAILED(status_of(a)) || !controller) {
    char reason[64];
    snprintf(reason, sizeof(reason), "WebView2 建立失败（0x%08lx）", (unsigned long)status_of(a));
    EMIT("unavailable", page->id, reason);
    return S_OK;
  }
  ICoreWebView2Controller_AddRef(controller);
  page->controller = controller;
  ICoreWebView2Controller_get_CoreWebView2(controller, &page->web);

  ICoreWebView2Settings *settings = NULL;
  if (SUCCEEDED(ICoreWebView2_get_Settings(page->web, &settings))) {
    ICoreWebView2Settings2 *more = NULL;
    ICoreWebView2Settings_put_IsScriptEnabled(settings, page->script);
    ICoreWebView2Settings_put_AreDevToolsEnabled(settings, page->debug);
    ICoreWebView2Settings_put_IsStatusBarEnabled(settings, FALSE);
    if (page->agent[0] && SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &IID_ICoreWebView2Settings2, (void **)&more))) {
      ICoreWebView2Settings2_put_UserAgent(more, page->agent);
      ICoreWebView2Settings2_Release(more);
    }
    ICoreWebView2Settings_Release(settings);
  }
  ICoreWebView2Controller2 *painted = NULL;
  if (page->color[0] && SUCCEEDED(ICoreWebView2Controller_QueryInterface(controller, &IID_ICoreWebView2Controller2, (void **)&painted))) {
    unsigned long argb = strtoul(page->color, NULL, 16);
    // 只支持完全透明和完全不透明
    COREWEBVIEW2_COLOR color = {(BYTE)(argb >> 24 ? 255 : 0), (BYTE)(argb >> 16), (BYTE)(argb >> 8), (BYTE)argb};
    ICoreWebView2Controller2_put_DefaultBackgroundColor(painted, color);
    ICoreWebView2Controller2_Release(painted);
  }

  EventRegistrationToken token;
  LISTEN(NavigationStarting, NavigationStarting, on_starting);
  LISTEN(NavigationCompleted, NavigationCompleted, on_completed);
  LISTEN(ContentLoading, ContentLoading, on_content);
  LISTEN(SourceChanged, SourceChanged, on_changed);
  LISTEN(HistoryChanged, HistoryChanged, on_changed);
  LISTEN(DocumentTitleChanged, DocumentTitleChanged, on_changed);
  LISTEN(NewWindowRequested, NewWindowRequested, on_window);
  LISTEN(WebMessageReceived, WebMessageReceived, on_message);
  LISTEN(ProcessFailed, ProcessFailed, on_failed);
  show(page);

  // 脚本登记好之后才能打开网页，否则第一个页面里没有发消息的对象
  if (page->channel_count) {
    wchar_t *source = injected(page);
    Handler *h = handler(&IID_ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler, page->id, "", on_injected);
    HRESULT hr = ICoreWebView2_AddScriptToExecuteOnDocumentCreated(
        page->web, source, (ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler *)h);
    handler_release(h);
    free(source);
    if (SUCCEEDED(hr)) return S_OK;
  }
  flush(page);
  return S_OK;
}

static void create_controller(Page *page) {
  Handler *h = handler(&IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, page->id, "", on_controller);
  ICoreWebView2Environment_CreateCoreWebView2Controller(
      environment, page->slot ? page->slot : parking, (ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *)h);
  handler_release(h);
}

static HRESULT on_environment(Handler *self, Page *none, void *a, void *b) {
  if (FAILED(status_of(a)) || !b) {
    environment_wanted = 0;
    for (Page *page = pages; page; page = page->next) EMIT("unavailable", page->id, "WebView2 启动失败");
    return S_OK;
  }
  environment = b;
  ICoreWebView2Environment_AddRef(environment);
  for (Page *page = pages; page; page = page->next) if (!page->controller) create_controller(page);
  return S_OK;
}

// 官方的加载方式要静态链接 10 MB 的库，或者随应用带一个 WebView2Loader.dll。应用旁边有这个 DLL 时
// 用它；没有时自己做它做的事：从注册表找到运行时，调用其中的入口。
typedef HRESULT(STDMETHODCALLTYPE *LoaderFn)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *,
                                             ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);
typedef HRESULT(STDMETHODCALLTYPE *RuntimeFn)(BOOL check_running, int kind, PCWSTR data, IUnknown *options,
                                              ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);

static HMODULE runtime(void) {
  static const wchar_t key[] = L"SOFTWARE\\Microsoft\\EdgeUpdate\\ClientState\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
  const HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
  for (int i = 0; i < 2; i++) {
    wchar_t dir[MAX_PATH], path[MAX_PATH + 80];
    DWORD size = sizeof(dir);
    if (RegGetValueW(roots[i], key, L"EBWebView", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, NULL, dir, &size)) continue;
    swprintf_s(path, MAX_PATH + 80, L"%ls\\EBWebView\\x64\\EmbeddedBrowserWebView.dll", dir);
    HMODULE module = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (module) return module;
  }
  return NULL;
}

static HRESULT load(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *done) {
  HMODULE loader = LoadLibraryExW(L"WebView2Loader.dll", NULL, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
  LoaderFn official = loader ? (LoaderFn)(void *)GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions") : NULL;
  if (official) return official(NULL, data_dir, NULL, done);
  HMODULE module = runtime();
  RuntimeFn create = module ? (RuntimeFn)(void *)GetProcAddress(module, "CreateWebViewEnvironmentWithOptionsInternal") : NULL;
  return create ? create(TRUE, 0, data_dir, NULL, done) : E_NOINTERFACE;
}

// 应用没有标识时，按可执行文件的名字存放网页数据。默认位置在可执行文件旁边，装进 Program Files 后写不进去。
static void default_data_dir(void) {
  wchar_t exe[MAX_PATH], *local = NULL;
  if (FAILED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local))) return;
  GetModuleFileNameW(NULL, exe, MAX_PATH);
  wchar_t *name = wcsrchr(exe, L'\\');
  name = name ? name + 1 : exe;
  wchar_t *dot = wcsrchr(name, L'.');
  if (dot) *dot = 0;
  size_t size = wcslen(local) + wcslen(name) + 12;
  data_dir = allocate(size * sizeof(wchar_t));
  swprintf_s(data_dir, size, L"%ls\\%ls\\WebView2", local, name);
  CoTaskMemFree(local);
}

static void start(Page *page) {
  if (environment) {
    create_controller(page);
    return;
  }
  if (environment_wanted) return;
  environment_wanted = 1;
  if (!parking) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    parking = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 100, 100, NULL, NULL, GetModuleHandleW(NULL), NULL);
  }
  if (!data_dir) default_data_dir();
  Handler *h = handler(&IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, "", "", on_environment);
  HRESULT hr = load((ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *)h);
  handler_release(h);
  if (FAILED(hr)) {
    environment_wanted = 0;
    EMIT("unavailable", page->id, hr == E_NOINTERFACE ? NO_RUNTIME : "WebView2 启动失败");
  }
}

// ---- 界面里的位置 ----

static void fit(Page *page) {
  RECT bounds;
  if (!page->controller || !page->slot) return;
  GetClientRect(page->slot, &bounds);
  ICoreWebView2Controller_put_Bounds(page->controller, bounds);
}

static void show(Page *page) {
  if (!page->controller) return;
  ICoreWebView2Controller_put_ParentWindow(page->controller, page->slot ? page->slot : parking);
  ICoreWebView2Controller_put_IsVisible(page->controller, page->slot != NULL);
  fit(page);
}

static Page *shown_in(HWND slot) {
  for (Page *page = pages; page; page = page->next) if (page->slot == slot) return page;
  return NULL;
}

// 应用窗口的消息。
static LRESULT CALLBACK parent_proc(HWND parent, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
  if (msg == WM_MOVE) {
    // 主窗口移动后要告诉 WebView2，下拉菜单等弹出的位置才对
    for (Page *page = pages; page; page = page->next) {
      if (page->slot && page->controller && GetParent(page->slot) == parent) {
        ICoreWebView2Controller_NotifyParentWindowPositionChanged(page->controller);
      }
    }
  } else if (msg == WM_PARENTNOTIFY && LOWORD(wp) == WM_DESTROY) {
    // 位置即将销毁，先把网页移走，不跟着销毁。不在 slot_proc 里处理 WM_DESTROY：框架 0.12.0 销毁
    // 原生视图时不把它转给视图自己的窗口过程
    Page *page = shown_in((HWND)lp);
    if (page) {
      page->slot = NULL;
      show(page);
    }
  } else if (msg == WM_NCDESTROY) {
    RemoveWindowSubclass(parent, parent_proc, id);
  }
  return DefSubclassProc(parent, msg, wp, lp);
}

static LRESULT CALLBACK slot_proc(HWND slot, UINT msg, WPARAM wp, LPARAM lp) {
  Page *page = shown_in(slot);
  if (page) {
    switch (msg) {
      case WM_SIZE:
        fit(page);
        break;
      case WM_SHOWWINDOW:
        if (page->controller) ICoreWebView2Controller_put_IsVisible(page->controller, wp != 0);
        break;
      case WM_SETFOCUS:
        if (page->controller) {
          ICoreWebView2Controller_MoveFocus(page->controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        }
        break;
      default: break;
    }
  }
  return DefWindowProcW(slot, msg, wp, lp);
}

// 参数是 {"page":"编号","interactive":真假}，由 webview.mbt 生成。
static int not_interactive(const char *params) { return strstr(params, "\"interactive\":false") != NULL; }

static HWND slot_create(HWND parent, const char *id, const char *params, const char *channel) {
  static ATOM atom;
  if (!atom) {
    WNDCLASSW info = {.lpfnWndProc = slot_proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"MoonbowWebView",
                      .hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512))};
    atom = RegisterClassW(&info);
  }
  const char *name = strstr(params, "\"page\":\"");
  char page_id[16] = "";
  if (name) sscanf_s(name + 8, "%15[0-9]", page_id, (unsigned)sizeof(page_id));
  HWND slot = CreateWindowExW(0, L"MoonbowWebView", L"", WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, 10, 10,
                              parent, NULL, GetModuleHandleW(NULL), NULL);
  if (!slot) return NULL;
  if (not_interactive(params)) EnableWindow(slot, FALSE);
  SetWindowSubclass(parent, parent_proc, 1, 0);
  Page *page = find_page(page_id);
  if (page) {
    page->slot = slot;
    show(page);
  }
  return slot;
}

static void slot_update(HWND slot, const char *params) { EnableWindow(slot, !not_interactive(params)); }

// ---- 命令 ----

static void bad_url(Page *page, const char *url) { EMIT("fail", page->id, url, "0", "网址无效"); }

static void open_url(Page *page, moonbow_webview_field *args, int count) {
  char *text = allocate(args[0].size + 1);
  memcpy(text, args[0].text, args[0].size);
  wchar_t *url = widen_n(args[0].text, args[0].size);
  HRESULT hr = E_FAIL;
  page->own++;
  ICoreWebView2_2 *web = NULL;
  ICoreWebView2Environment2 *env = NULL;
  if (count > 2 && SUCCEEDED(ICoreWebView2_QueryInterface(page->web, &IID_ICoreWebView2_2, (void **)&web)) &&
      SUCCEEDED(ICoreWebView2Environment_QueryInterface(environment, &IID_ICoreWebView2Environment2, (void **)&env))) {
    size_t size = 1;
    for (int i = 1; i < count; i++) size += args[i].size + 2;
    char *headers = allocate(size), *out = headers;
    for (int i = 1; i + 1 < count; i += 2) {
      memcpy(out, args[i].text, args[i].size);
      out += args[i].size;
      *out++ = ':', *out++ = ' ';
      memcpy(out, args[i + 1].text, args[i + 1].size);
      out += args[i + 1].size;
      *out++ = '\r', *out++ = '\n';
    }
    wchar_t *wide = widen_n(headers, (size_t)(out - headers));
    ICoreWebView2WebResourceRequest *request = NULL;
    hr = ICoreWebView2Environment2_CreateWebResourceRequest(env, url, L"GET", NULL, wide, &request);
    if (SUCCEEDED(hr)) {
      hr = ICoreWebView2_2_NavigateWithWebResourceRequest(web, request);
      ICoreWebView2WebResourceRequest_Release(request);
    }
    free(wide);
    free(headers);
  } else {
    hr = ICoreWebView2_Navigate(page->web, url);
  }
  if (web) ICoreWebView2_2_Release(web);
  if (env) ICoreWebView2Environment2_Release(env);
  if (FAILED(hr)) {
    page->own--;
    bad_url(page, text);
  }
  free(url);
  free(text);
}

static HRESULT on_script(Handler *self, Page *page, void *a, void *b) {
  ICoreWebView2ExecuteScriptResult *result = b;
  BOOL success = FALSE;
  wchar_t *raw = NULL;
  if (FAILED(status_of(a)) || !result) {
    EMIT("reply", self->call);
    return S_OK;
  }
  ICoreWebView2ExecuteScriptResult_get_Succeeded(result, &success);
  if (success) {
    ICoreWebView2ExecuteScriptResult_get_ResultAsJson(result, &raw);
    char *json = take(raw);
    EMIT("reply", self->call, "1", json);
    free(json);
  } else {
    ICoreWebView2ScriptException *exception = NULL;
    ICoreWebView2ExecuteScriptResult_get_Exception(result, &exception);
    if (exception) {
      ICoreWebView2ScriptException_get_Message(exception, &raw);
      ICoreWebView2ScriptException_Release(exception);
    }
    char *message = take(raw);
    EMIT("reply", self->call, "0", message);
    free(message);
  }
  return S_OK;
}

// 旧的运行时不报告异常。
static HRESULT on_plain_script(Handler *self, Page *page, void *a, void *b) {
  if (FAILED(status_of(a))) {
    EMIT("reply", self->call);
  } else {
    char *json = narrow(b);
    EMIT("reply", self->call, "1", json[0] ? json : "null");
    free(json);
  }
  return S_OK;
}

static void run_script(Page *page, const char *call, const wchar_t *source) {
  ICoreWebView2_21 *web = NULL;
  if (SUCCEEDED(ICoreWebView2_QueryInterface(page->web, &IID_ICoreWebView2_21, (void **)&web))) {
    Handler *h = handler(&IID_ICoreWebView2ExecuteScriptWithResultCompletedHandler, page->id, call, on_script);
    ICoreWebView2_21_ExecuteScriptWithResult(web, source, (ICoreWebView2ExecuteScriptWithResultCompletedHandler *)h);
    handler_release(h);
    ICoreWebView2_21_Release(web);
    return;
  }
  Handler *h = handler(&IID_ICoreWebView2ExecuteScriptCompletedHandler, page->id, call, on_plain_script);
  ICoreWebView2_ExecuteScript(page->web, source, (ICoreWebView2ExecuteScriptCompletedHandler *)h);
  handler_release(h);
}

static HRESULT on_cookies(Handler *self, Page *page, void *a, void *b) {
  ICoreWebView2CookieList *list = b;
  UINT count = 0;
  if (FAILED(status_of(a)) || !list || FAILED(ICoreWebView2CookieList_get_Count(list, &count))) {
    EMIT("reply", self->call);
    return S_OK;
  }
  const char **texts = allocate((3 + 2 * (size_t)count) * sizeof(char *));
  int n = 3;
  texts[0] = "reply", texts[1] = self->call, texts[2] = "1";
  for (UINT i = 0; i < count; i++) {
    ICoreWebView2Cookie *cookie = NULL;
    wchar_t *raw = NULL;
    if (FAILED(ICoreWebView2CookieList_GetValueAtIndex(list, i, &cookie))) continue;
    ICoreWebView2Cookie_get_Name(cookie, &raw);
    texts[n++] = take(raw);
    raw = NULL;
    ICoreWebView2Cookie_get_Value(cookie, &raw);
    texts[n++] = take(raw);
    ICoreWebView2Cookie_Release(cookie);
  }
  emit(n, texts);
  for (int i = 3; i < n; i++) free((void *)texts[i]);
  free((void *)texts);
  return S_OK;
}

static HRESULT on_cleared(Handler *self, Page *page, void *a, void *b) {
  EMIT("reply", self->call, "1");
  return S_OK;
}

// 主机名，写入 Cookie 时没有给域的用它。
static wchar_t *host_of(const wchar_t *url) {
  const wchar_t *start = wcsstr(url, L"://");
  start = start ? start + 3 : url;
  const wchar_t *end = start + wcscspn(start, L"/?#");
  for (const wchar_t *p = start; p < end; p++) if (*p == L'@') start = p + 1;
  const wchar_t *port = *start == L'[' ? wcschr(start, L']') : start;
  while (port && port < end && *port != L':') port++;
  if (port && port < end) end = port;
  wchar_t *out = allocate(((size_t)(end - start) + 1) * sizeof(wchar_t));
  memcpy(out, start, (size_t)(end - start) * sizeof(wchar_t));
  return out;
}

static int set_cookie(ICoreWebView2CookieManager *manager, moonbow_webview_field *args) {
  wchar_t *wide[9];
  for (int i = 1; i < 10; i++) wide[i - 1] = widen_n(args[i].text, args[i].size);
  const wchar_t *url = wide[0], *name = wide[2], *value = wide[3], *domain = wide[4], *path = wide[5];
  wchar_t *host = host_of(url);
  ICoreWebView2Cookie *cookie = NULL;
  HRESULT hr = host[0] ? ICoreWebView2CookieManager_CreateCookie(manager, name, value, domain[0] ? domain : host, path, &cookie) : E_INVALIDARG;
  if (SUCCEEDED(hr)) {
    ICoreWebView2Cookie_put_IsSecure(cookie, wide[6][0] == L'1');
    ICoreWebView2Cookie_put_IsHttpOnly(cookie, wide[7][0] == L'1');
    if (wide[8][0]) {
      FILETIME now;
      GetSystemTimeAsFileTime(&now);
      double seconds = (double)(((ULONGLONG)now.dwHighDateTime << 32 | now.dwLowDateTime) / 10000000ULL) - 11644473600.0;
      ICoreWebView2Cookie_put_Expires(cookie, seconds + (double)_wcstoi64(wide[8], NULL, 10));
    }
    hr = ICoreWebView2CookieManager_AddOrUpdateCookie(manager, cookie);
    ICoreWebView2Cookie_Release(cookie);
  }
  free(host);
  for (int i = 0; i < 9; i++) free(wide[i]);
  return SUCCEEDED(hr);
}

// Cookie 和数据只能通过某个网页操作，编号 0 是为此建立的、不显示的网页。
static void run_shared(Page *page, const char *name, moonbow_webview_field *args) {
  char call[16];
  snprintf(call, sizeof(call), "%.*s", (int)args[0].size, args[0].text);
  if (!strcmp(name, "clear")) {
    ICoreWebView2_13 *web = NULL;
    ICoreWebView2Profile *profile = NULL;
    ICoreWebView2Profile2 *more = NULL;
    HRESULT hr = ICoreWebView2_QueryInterface(page->web, &IID_ICoreWebView2_13, (void **)&web);
    if (SUCCEEDED(hr)) hr = ICoreWebView2_13_get_Profile(web, &profile);
    if (SUCCEEDED(hr)) hr = ICoreWebView2Profile_QueryInterface(profile, &IID_ICoreWebView2Profile2, (void **)&more);
    if (SUCCEEDED(hr)) {
      Handler *h = handler(&IID_ICoreWebView2ClearBrowsingDataCompletedHandler, page->id, call, on_cleared);
      hr = ICoreWebView2Profile2_ClearBrowsingDataAll(more, (ICoreWebView2ClearBrowsingDataCompletedHandler *)h);
      handler_release(h);
    }
    if (more) ICoreWebView2Profile2_Release(more);
    if (profile) ICoreWebView2Profile_Release(profile);
    if (web) ICoreWebView2_13_Release(web);
    if (FAILED(hr)) EMIT("reply", call);
    return;
  }
  ICoreWebView2_2 *web = NULL;
  ICoreWebView2CookieManager *manager = NULL;
  if (FAILED(ICoreWebView2_QueryInterface(page->web, &IID_ICoreWebView2_2, (void **)&web))) {
    EMIT("reply", call);
    return;
  }
  ICoreWebView2_2_get_CookieManager(web, &manager);
  if (!strcmp(name, "cookie_set")) {
    EMIT("reply", call, set_cookie(manager, args) ? "1" : "0");
  } else {
    wchar_t *url = widen_n(args[1].text, args[1].size);
    Handler *h = handler(&IID_ICoreWebView2GetCookiesCompletedHandler, page->id, call, on_cookies);
    ICoreWebView2CookieManager_GetCookies(manager, url, (ICoreWebView2GetCookiesCompletedHandler *)h);
    handler_release(h);
    free(url);
  }
  ICoreWebView2CookieManager_Release(manager);
  ICoreWebView2_2_Release(web);
}

static int split(const uint8_t *data, size_t size, moonbow_webview_field **out) {
  int count = 0;
  moonbow_webview_field field;
  const uint8_t *p = data;
  size_t left = size;
  while (moonbow_webview_next(&p, &left, &field)) count++;
  *out = allocate((size_t)count * sizeof(field));
  for (int i = 0; i < count; i++) moonbow_webview_next(&data, &size, *out + i);
  return count;
}

static void copy_field(char *out, size_t size, const moonbow_webview_field *field) {
  snprintf(out, size, "%.*s", (int)field->size, field->text);
}

static void run(Page *page, const uint8_t *data, size_t size) {
  moonbow_webview_field *fields;
  char name[16];
  int count = split(data, size, &fields);
  copy_field(name, sizeof(name), &fields[0]);
  moonbow_webview_field *args = fields + 2;
  if (!strcmp(page->id, "0")) {
    run_shared(page, name, args);
  } else if (!strcmp(name, "url")) {
    open_url(page, args, count - 2);
  } else if (!strcmp(name, "html")) {
    wchar_t *html = widen_n(args[0].text, args[0].size);
    page->own++;
    if (FAILED(ICoreWebView2_NavigateToString(page->web, html))) {
      page->own--;
      EMIT("fail", page->id, "about:blank", "0", "HTML 太大");
    }
    free(html);
  } else if (!strcmp(name, "reload")) {
    ICoreWebView2_Reload(page->web);
  } else if (!strcmp(name, "stop")) {
    ICoreWebView2_Stop(page->web);
  } else if (!strcmp(name, "back")) {
    ICoreWebView2_GoBack(page->web);
  } else if (!strcmp(name, "forward")) {
    ICoreWebView2_GoForward(page->web);
  } else if (!strcmp(name, "script")) {
    char call[16];
    copy_field(call, sizeof(call), &args[0]);
    wchar_t *source = widen_n(args[1].text, args[1].size);
    run_script(page, call, source);
    free(source);
  }
  free(fields);
}

static void create(const char *id, moonbow_webview_field *args, int count) {
  Page *page = add_page(id);
  page->script = args[0].text[0] == '1';
  page->debug = args[1].text[0] == '1';
  page->asks = args[2].text[0] == '1';
  copy_field(page->color, sizeof(page->color), &args[3]);
  page->agent = widen_n(args[4].text, args[4].size);
  if (!data_dir && args[5].size) data_dir = widen_n(args[5].text, args[5].size);
  page->channel_count = count - 6;
  page->channels = allocate((size_t)page->channel_count * sizeof(wchar_t *));
  for (int i = 0; i < page->channel_count; i++) page->channels[i] = widen_n(args[6 + i].text, args[6 + i].size);
  start(page);
}

static void dispose(Page *page) {
  Page **link = &pages;
  while (*link != page) link = &(*link)->next;
  *link = page->next;
  drop(page);
  while (page->first) {
    Command *next = page->first->next;
    free(page->first);
    page->first = next;
  }
  for (int i = 0; i < page->channel_count; i++) free(page->channels[i]);
  free(page->channels);
  free(page->agent);
  free(page);
}

void moonbow_webview_perform(const uint8_t *data, size_t size) {
  static int installed;
  if (!installed) {
    installed = 1;
    gpui_host_view_register_factory(KIND, slot_create, slot_update);
  }
  moonbow_webview_field *fields;
  char name[16], id[16];
  int count = split(data, size, &fields);
  copy_field(name, sizeof(name), &fields[0]);
  copy_field(id, sizeof(id), &fields[1]);
  if (!strcmp(name, "create")) {
    create(id, fields + 2, count - 2);
    free(fields);
    return;
  }
  free(fields);
  Page *page = find_page(id);
  if (!page && !strcmp(id, "0")) {
    page = add_page(id);
    page->agent = allocate(sizeof(wchar_t));
    start(page);
  }
  if (!page) return;
  if (!strcmp(name, "dispose")) {
    dispose(page);
  } else if (page->ready) {
    run(page, data, size);
  } else {
    Command *command = allocate(sizeof(*command) + size);
    command->size = size;
    memcpy(command->data, data, size);
    *page->last = command;
    page->last = &command->next;
  }
}
#endif
