#ifdef __APPLE__
// macOS、iOS：WKWebView。命令和事件的格式见 bridge.h，全部在主线程上。
#include <TargetConditionals.h>
#import <WebKit/WebKit.h>
#include "bridge.h"

#if TARGET_OS_IOS
#import <moonbow/GPUI.h>
typedef UIView PlatformView;
#else
#import <AppKit/AppKit.h>
typedef NSView PlatformView;
typedef NSView *(*gpui_view_create_fn)(const char *id, const char *params_json, const char *channel);
typedef void (*gpui_view_params_fn)(NSView *view, const char *params_json);
extern void gpui_mbt_view_register_factory(const char *kind, gpui_view_create_fn create,
                                           gpui_view_params_fn update);
#endif

// 登记视图的函数在框架的宿主包里，应用的单元测试不链接它。这里的弱定义只在那时用上，否则会报找不到符号
#if TARGET_OS_IOS
__attribute__((weak)) void gpui_ios_register_platform_view(NSString *name, GPUIPlatformViewFactory factory) {}
#else
__attribute__((weak)) void gpui_mbt_view_register_factory(const char *name, gpui_view_create_fn create,
                                                          gpui_view_params_fn update) {}
#endif

static NSString *const kind = @"xlz-star/moonbow_webview";

@class MoonbowWebPage;
static NSMutableDictionary<NSString *, MoonbowWebPage *> *pages;

static void emit(NSArray<NSString *> *texts) {
  moonbow_webview_field fields[texts.count];
  NSMutableArray<NSData *> *keep = [NSMutableArray array];
  for (NSUInteger i = 0; i < texts.count; i++) {
    // 网页里的文字可能带落单的代理项，换成问号
    NSData *data = [texts[i] dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES] ?: [NSData data];
    [keep addObject:data];
    fields[i] = (moonbow_webview_field){data.bytes, data.length};
  }
  moonbow_webview_emit(fields, (int)texts.count);
}

static NSString *text(id value) { return [value isKindOfClass:NSString.class] ? value : @""; }

static BOOL loadable(NSURL *url) { return moonbow_webview_loadable(url.absoluteString.UTF8String ?: ""); }

// 系统框架里的译文，按系统语言找。应用没有本地化时 NSBundle 只给英文。
static NSString *localized(NSString *key) {
#if TARGET_OS_IOS
  NSBundle *base = [NSBundle bundleForClass:UIView.class];
#else
  NSBundle *base = [NSBundle bundleForClass:NSView.class];
#endif
  NSString *language = [NSBundle preferredLocalizationsFromArray:base.localizations
                                                  forPreferences:NSLocale.preferredLanguages].firstObject;
  NSString *path = [base pathForResource:language ofType:@"lproj"];
  return [(path ? [NSBundle bundleWithPath:path] : base) localizedStringForKey:key value:key table:nil];
}

@interface MoonbowWebPage : NSObject <WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler>
@end

@implementation MoonbowWebPage {
  NSString *_id;
  WKWebView *_web;
  BOOL _asks;
  // 应用自己发起、还没轮到放行的加载
  int _own;
  int _token;
  NSMutableDictionary<NSString *, void (^)(WKNavigationActionPolicy)> *_asked;
  BOOL _changed;
}

static NSArray<NSString *> *observed(void) {
  return @[ @"URL", @"title", @"estimatedProgress", @"loading", @"canGoBack", @"canGoForward" ];
}

- (instancetype)initWithId:(NSString *)identifier options:(NSArray<NSString *> *)options {
  if (!(self = [super init])) return nil;
  _id = identifier;
  _asks = [options[2] isEqualToString:@"1"];
  _asked = [NSMutableDictionary dictionary];
  WKWebViewConfiguration *config = [[WKWebViewConfiguration alloc] init];
  config.defaultWebpagePreferences.allowsContentJavaScript = [options[0] isEqualToString:@"1"];
  for (NSUInteger i = 6; i < options.count; i++) {
    NSString *name = options[i];
    NSString *source = [NSString stringWithFormat:@"window.%@={postMessage:m=>window.webkit.messageHandlers.%@"
                                                  @".postMessage(String(m))}", name, name];
    [config.userContentController addScriptMessageHandler:self name:name];
    [config.userContentController
        addUserScript:[[WKUserScript alloc] initWithSource:source
                                             injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                          forMainFrameOnly:YES]];
  }
#if TARGET_OS_IOS
  config.allowsInlineMediaPlayback = YES;
#endif
  _web = [[WKWebView alloc] initWithFrame:CGRectMake(0, 0, 100, 100) configuration:config];
  _web.navigationDelegate = self;
  _web.UIDelegate = self;
  if (options[4].length) _web.customUserAgent = options[4];
  if ([options[1] isEqualToString:@"1"]) {
    if (@available(iOS 16.4, macOS 13.3, *)) _web.inspectable = YES;
  }
  if (options[3].length) {
    unsigned argb = (unsigned)strtoul(options[3].UTF8String, NULL, 16);
    CGFloat r = (argb >> 16 & 255) / 255.0, g = (argb >> 8 & 255) / 255.0, b = (argb & 255) / 255.0,
            a = (argb >> 24) / 255.0;
#if TARGET_OS_IOS
    _web.opaque = NO;
    _web.backgroundColor = [UIColor colorWithRed:r green:g blue:b alpha:a];
#else
    if (@available(macOS 12.0, *)) _web.underPageBackgroundColor = [NSColor colorWithSRGBRed:r green:g blue:b alpha:a];
#endif
  }
#if TARGET_OS_IOS
  // 位置由界面决定，不再为安全区加边距
  _web.scrollView.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
  _web.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
#else
  _web.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
#endif
  for (NSString *key in observed()) [_web addObserver:self forKeyPath:key options:0 context:NULL];
  return self;
}

- (void)dispose {
  for (NSString *key in observed()) [_web removeObserver:self forKeyPath:key];
  _web.navigationDelegate = nil;
  _web.UIDelegate = nil;
  // 它持有消息的接收者，不移除就是循环引用
  [_web.configuration.userContentController removeAllUserScripts];
  if (@available(iOS 14.0, macOS 11.0, *)) [_web.configuration.userContentController removeAllScriptMessageHandlers];
  [_web stopLoading];
  [_web removeFromSuperview];
  // WebKit 要求每个都得到答复
  for (void (^decide)(WKNavigationActionPolicy) in _asked.allValues) decide(WKNavigationActionPolicyCancel);
  [_asked removeAllObjects];
}

- (void)showIn:(PlatformView *)slot {
  _web.frame = slot.bounds;
  [slot addSubview:_web];
}

// ---- 命令 ----

- (void)fail:(NSString *)url code:(NSInteger)code message:(NSString *)message {
  emit(@[ @"fail", _id, url ?: @"", @(code).stringValue, message ?: @"" ]);
}

- (void)perform:(NSString *)name arguments:(NSArray<NSString *> *)args {
  if ([name isEqualToString:@"url"]) {
    NSURL *url = [NSURL URLWithString:args[0]];
    if (!url) {
      NSError *error = [NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorBadURL userInfo:nil];
      [self fail:args[0] code:error.code message:error.localizedDescription];
      return;
    }
    NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:url];
    for (NSUInteger i = 1; i + 1 < args.count; i += 2) [request setValue:args[i + 1] forHTTPHeaderField:args[i]];
    _own++;
    [_web loadRequest:request];
  } else if ([name isEqualToString:@"html"]) {
    _own++;
    [_web loadHTMLString:args[0] baseURL:args[1].length ? [NSURL URLWithString:args[1]] : nil];
  } else if ([name isEqualToString:@"reload"]) {
    [_web reload];
  } else if ([name isEqualToString:@"stop"]) {
    [_web stopLoading];
  } else if ([name isEqualToString:@"back"]) {
    [_web goBack];
  } else if ([name isEqualToString:@"forward"]) {
    [_web goForward];
  } else if ([name isEqualToString:@"decide"]) {
    void (^decide)(WKNavigationActionPolicy) = _asked[args[0]];
    [_asked removeObjectForKey:args[0]];
    if (decide) decide([args[1] isEqualToString:@"1"] ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
  } else if ([name isEqualToString:@"script"]) {
    [self run:args[1] call:args[0]];
  }
}

- (void)run:(NSString *)source call:(NSString *)call {
  [_web evaluateJavaScript:source completionHandler:^(id value, NSError *error) {
    // 函数、DOM 节点等不能带出网页的值也算错误，其他平台得到的是空值
    if (error && !([error.domain isEqualToString:WKErrorDomain] && error.code == WKErrorJavaScriptResultTypeIsUnsupported)) {
      NSString *message = error.userInfo[@"WKJavaScriptExceptionMessage"] ?: error.localizedDescription;
      emit(@[ @"reply", call, @"0", message ]);
      return;
    }
    NSString *json = @"null";
    if (value && [NSJSONSerialization isValidJSONObject:@[ value ]]) {
      NSData *data = [NSJSONSerialization dataWithJSONObject:value options:NSJSONWritingFragmentsAllowed error:nil];
      json = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] ?: json;
    }
    emit(@[ @"reply", call, @"1", json ]);
  }];
}

// ---- 事件 ----

// 一次操作常常连着改几个属性，合成一条
- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)object change:(NSDictionary *)change context:(void *)context {
  if (_changed) return;
  _changed = YES;
  dispatch_async(dispatch_get_main_queue(), ^{
    self->_changed = NO;
    WKWebView *web = self->_web;
    emit(@[
      @"state", self->_id, web.URL.absoluteString ?: @"", web.title ?: @"",
      @((int)(web.estimatedProgress * 100)).stringValue, web.canGoBack ? @"1" : @"0",
      web.canGoForward ? @"1" : @"0", web.loading ? @"1" : @"0"
    ]);
  });
}

- (void)userContentController:(WKUserContentController *)controller didReceiveScriptMessage:(WKScriptMessage *)message {
  if (message.frameInfo.mainFrame) emit(@[ @"message", _id, message.name, text(message.body) ]);
}

- (void)webView:(WKWebView *)web
    decidePolicyForNavigationAction:(WKNavigationAction *)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decide {
  NSURL *url = action.request.URL;
  // 新窗口：放行之后由 createWebViewWithConfiguration 改在当前页打开，那时再问
  if (!action.targetFrame || !action.targetFrame.mainFrame) {
    decide(action.targetFrame || loadable(url) || _asks ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
    return;
  }
  WKNavigationType type = action.navigationType;
  if (type == WKNavigationTypeBackForward || type == WKNavigationTypeReload) {
    decide(WKNavigationActionPolicyAllow);
  } else if (_own > 0) {
    _own--;
    decide(WKNavigationActionPolicyAllow);
  } else if (_asks) {
    NSString *token = @(++_token).stringValue;
    _asked[token] = [decide copy];
    emit(@[ @"navigate", _id, token, url.absoluteString ?: @"" ]);
  } else {
    decide(loadable(url) ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
  }
}

- (void)webView:(WKWebView *)web
    decidePolicyForNavigationResponse:(WKNavigationResponse *)response
                      decisionHandler:(void (^)(WKNavigationResponsePolicy))decide {
  NSHTTPURLResponse *http = (NSHTTPURLResponse *)response.response;
  if (response.forMainFrame && [http isKindOfClass:NSHTTPURLResponse.class] && http.statusCode >= 400) {
    emit(@[ @"http", _id, http.URL.absoluteString ?: @"", @(http.statusCode).stringValue ]);
  }
  decide(response.canShowMIMEType ? WKNavigationResponsePolicyAllow : WKNavigationResponsePolicyCancel);
}

- (void)webView:(WKWebView *)web didStartProvisionalNavigation:(WKNavigation *)navigation {
  emit(@[ @"start", _id, web.URL.absoluteString ?: @"" ]);
}

- (void)webView:(WKWebView *)web didFinishNavigation:(WKNavigation *)navigation {
  _own = 0;
  emit(@[ @"finish", _id, web.URL.absoluteString ?: @"" ]);
}

- (void)failed:(NSError *)error {
  // 被新的加载顶掉、应用拦下、内容不能显示（下载）都不是加载失败。102 是 WebKit 的 FrameLoadInterrupted
  if ([error.domain isEqualToString:NSURLErrorDomain] && error.code == NSURLErrorCancelled) return;
  if ([error.domain isEqualToString:@"WebKitErrorDomain"] && error.code == 102) return;
  _own = 0;
  [self fail:error.userInfo[NSURLErrorFailingURLStringErrorKey] code:error.code message:error.localizedDescription];
}

- (void)webView:(WKWebView *)web didFailProvisionalNavigation:(WKNavigation *)navigation withError:(NSError *)error {
  [self failed:error];
}

- (void)webView:(WKWebView *)web didFailNavigation:(WKNavigation *)navigation withError:(NSError *)error {
  [self failed:error];
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView *)web {
  _own = 0;
  emit(@[ @"crash", _id ]);
}

// ---- 新窗口、对话框、选文件 ----

- (WKWebView *)webView:(WKWebView *)web
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
               forNavigationAction:(WKNavigationAction *)action
                    windowFeatures:(WKWindowFeatures *)features {
  if (action.request.URL.absoluteString.length) [web loadRequest:action.request];
  return nil;
}

#if TARGET_OS_IOS
// 没有窗口可以弹时按取消处理，网页不会一直等着。
- (BOOL)present:(UIAlertController *)alert {
  UIViewController *top = _web.window.rootViewController;
  while (top.presentedViewController) top = top.presentedViewController;
  [top presentViewController:alert animated:YES completion:nil];
  return top != nil;
}

- (void)webView:(WKWebView *)web
    runJavaScriptAlertPanelWithMessage:(NSString *)message
                      initiatedByFrame:(WKFrameInfo *)frame
                     completionHandler:(void (^)(void))done {
  UIAlertController *alert = [UIAlertController alertControllerWithTitle:nil message:message
                                                          preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:localized(@"OK") style:UIAlertActionStyleDefault
                                          handler:^(UIAlertAction *action) { done(); }]];
  if (![self present:alert]) done();
}

- (void)webView:(WKWebView *)web
    runJavaScriptConfirmPanelWithMessage:(NSString *)message
                        initiatedByFrame:(WKFrameInfo *)frame
                       completionHandler:(void (^)(BOOL))done {
  UIAlertController *alert = [UIAlertController alertControllerWithTitle:nil message:message
                                                          preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:localized(@"Cancel") style:UIAlertActionStyleCancel
                                          handler:^(UIAlertAction *action) { done(NO); }]];
  [alert addAction:[UIAlertAction actionWithTitle:localized(@"OK") style:UIAlertActionStyleDefault
                                          handler:^(UIAlertAction *action) { done(YES); }]];
  if (![self present:alert]) done(NO);
}

- (void)webView:(WKWebView *)web
    runJavaScriptTextInputPanelWithPrompt:(NSString *)prompt
                              defaultText:(NSString *)value
                         initiatedByFrame:(WKFrameInfo *)frame
                        completionHandler:(void (^)(NSString *))done {
  UIAlertController *alert = [UIAlertController alertControllerWithTitle:nil message:prompt
                                                          preferredStyle:UIAlertControllerStyleAlert];
  [alert addTextFieldWithConfigurationHandler:^(UITextField *field) { field.text = value; }];
  [alert addAction:[UIAlertAction actionWithTitle:localized(@"Cancel") style:UIAlertActionStyleCancel
                                          handler:^(UIAlertAction *action) { done(nil); }]];
  __weak UIAlertController *weak = alert;
  [alert addAction:[UIAlertAction actionWithTitle:localized(@"OK") style:UIAlertActionStyleDefault
                                          handler:^(UIAlertAction *action) { done(weak.textFields.firstObject.text ?: @""); }]];
  if (![self present:alert]) done(nil);
}
#else
- (void)show:(NSAlert *)alert done:(void (^)(BOOL))done {
  if (!_web.window) {
    done(NO);
    return;
  }
  [alert beginSheetModalForWindow:_web.window completionHandler:^(NSModalResponse response) {
    done(response == NSAlertFirstButtonReturn);
  }];
}

- (void)webView:(WKWebView *)web
    runJavaScriptAlertPanelWithMessage:(NSString *)message
                      initiatedByFrame:(WKFrameInfo *)frame
                     completionHandler:(void (^)(void))done {
  NSAlert *alert = [[NSAlert alloc] init];
  alert.messageText = message;
  [alert addButtonWithTitle:localized(@"OK")];
  [self show:alert done:^(BOOL accepted) { done(); }];
}

- (void)webView:(WKWebView *)web
    runJavaScriptConfirmPanelWithMessage:(NSString *)message
                        initiatedByFrame:(WKFrameInfo *)frame
                       completionHandler:(void (^)(BOOL))done {
  NSAlert *alert = [[NSAlert alloc] init];
  alert.messageText = message;
  [alert addButtonWithTitle:localized(@"OK")];
  [alert addButtonWithTitle:localized(@"Cancel")];
  [self show:alert done:done];
}

- (void)webView:(WKWebView *)web
    runJavaScriptTextInputPanelWithPrompt:(NSString *)prompt
                              defaultText:(NSString *)value
                         initiatedByFrame:(WKFrameInfo *)frame
                        completionHandler:(void (^)(NSString *))done {
  NSAlert *alert = [[NSAlert alloc] init];
  alert.messageText = prompt;
  NSTextField *field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 240, 24)];
  field.stringValue = value ?: @"";
  alert.accessoryView = field;
  [alert addButtonWithTitle:localized(@"OK")];
  [alert addButtonWithTitle:localized(@"Cancel")];
  [self show:alert done:^(BOOL accepted) { done(accepted ? field.stringValue : nil); }];
  [alert.window makeFirstResponder:field];
}

// iOS 由系统自己弹出选择器
- (void)webView:(WKWebView *)web
    runOpenPanelWithParameters:(WKOpenPanelParameters *)parameters
              initiatedByFrame:(WKFrameInfo *)frame
             completionHandler:(void (^)(NSArray<NSURL *> *))done {
  if (!_web.window) {
    done(nil);
    return;
  }
  NSOpenPanel *panel = [NSOpenPanel openPanel];
  panel.allowsMultipleSelection = parameters.allowsMultipleSelection;
  panel.canChooseDirectories = parameters.allowsDirectories;
  panel.canChooseFiles = !parameters.allowsDirectories;
  [panel beginSheetModalForWindow:_web.window completionHandler:^(NSModalResponse response) {
    done(response == NSModalResponseOK ? panel.URLs : nil);
  }];
}
#endif
@end

// ---- Cookie 和数据 ----

static BOOL cookie_matches(NSHTTPCookie *cookie, NSURL *url) {
  NSString *host = url.host.lowercaseString, *domain = cookie.domain.lowercaseString;
  if ([domain hasPrefix:@"."]) {
    if (![host isEqualToString:[domain substringFromIndex:1]] && ![host hasSuffix:domain]) return NO;
  } else if (![host isEqualToString:domain]) {
    return NO;
  }
  if (cookie.secure && ![url.scheme.lowercaseString isEqualToString:@"https"]) return NO;
  NSString *path = url.path.length ? url.path : @"/", *scope = cookie.path.length ? cookie.path : @"/";
  return [path isEqualToString:scope] || ([path hasPrefix:scope] &&
      ([scope hasSuffix:@"/"] || [path characterAtIndex:scope.length] == '/'));
}

static void perform_shared(NSString *name, NSArray<NSString *> *args) {
  NSString *call = args[0];
  WKWebsiteDataStore *store = WKWebsiteDataStore.defaultDataStore;
  if ([name isEqualToString:@"cookie_set"]) {
    NSURL *url = [NSURL URLWithString:args[1]];
    NSHTTPCookie *cookie = url ? [NSHTTPCookie cookiesWithResponseHeaderFields:@{@"Set-Cookie" : args[2]}
                                                                        forURL:url].firstObject : nil;
    if (!cookie) {
      emit(@[ @"reply", call, @"0" ]);
      return;
    }
    [store.httpCookieStore setCookie:cookie completionHandler:^{ emit(@[ @"reply", call, @"1" ]); }];
  } else if ([name isEqualToString:@"cookie_get"]) {
    NSURL *url = [NSURL URLWithString:args[1]];
    [store.httpCookieStore getAllCookies:^(NSArray<NSHTTPCookie *> *cookies) {
      NSMutableArray<NSString *> *reply = [@[ @"reply", call, @"1" ] mutableCopy];
      for (NSHTTPCookie *cookie in cookies) {
        if (cookie_matches(cookie, url)) [reply addObjectsFromArray:@[ cookie.name, cookie.value ]];
      }
      emit(reply);
    }];
  } else {
    [store removeDataOfTypes:WKWebsiteDataStore.allWebsiteDataTypes modifiedSince:NSDate.distantPast
           completionHandler:^{ emit(@[ @"reply", call, @"1" ]); }];
  }
}

// ---- 入口 ----

static PlatformView *slot_for(id params) {
  PlatformView *slot = [[PlatformView alloc] initWithFrame:CGRectMake(0, 0, 100, 100)];
  NSString *identifier = [params isKindOfClass:NSDictionary.class] ? text(params[@"page"]) : @"";
  [pages[identifier] showIn:slot];
  return slot;
}

#if !TARGET_OS_IOS
static NSView *create_slot(const char *identifier, const char *params, const char *channel) {
  NSData *data = [NSData dataWithBytes:params length:strlen(params)];
  return slot_for([NSJSONSerialization JSONObjectWithData:data options:0 error:nil]);
}
#endif

static void install(void) {
  if (pages) return;
  pages = [NSMutableDictionary dictionary];
#if TARGET_OS_IOS
  gpui_ios_register_platform_view(kind, ^UIView *(GPUIPlatformViewRequest *request) { return slot_for(request.params); });
#else
  gpui_mbt_view_register_factory(kind.UTF8String, create_slot, NULL);
#endif
}

void moonbow_webview_perform(const uint8_t *data, size_t size) {
  @autoreleasepool {
    install();
    NSMutableArray<NSString *> *fields = [NSMutableArray array];
    moonbow_webview_field field;
    while (moonbow_webview_next(&data, &size, &field)) {
      [fields addObject:[[NSString alloc] initWithBytes:field.text length:field.size encoding:NSUTF8StringEncoding] ?: @""];
    }
    NSString *name = fields[0], *identifier = fields[1];
    NSArray<NSString *> *args = [fields subarrayWithRange:NSMakeRange(2, fields.count - 2)];
    if ([identifier isEqualToString:@"0"]) {
      perform_shared(name, args);
    } else if ([name isEqualToString:@"create"]) {
      pages[identifier] = [[MoonbowWebPage alloc] initWithId:identifier options:args];
    } else if ([name isEqualToString:@"dispose"]) {
      [pages[identifier] dispose];
      [pages removeObjectForKey:identifier];
    } else {
      [pages[identifier] perform:name arguments:args];
    }
  }
}
#endif
