// 网页对象和它的事件。网页独立于界面元素：`WebView::view` 只决定它显示在哪里，元素不再绘制时
// 网页照常存在，再次绘制时接着显示原来的内容。

///|
/// 原生视图的种类，也是移动端的通道名。
const NAME : String = "xlz-star/moonbow_webview"

///|
/// 建立网页时定下的选项。
pub(all) struct Options {
  /// 允许网页运行 JavaScript
  javascript : Bool
  /// 整个替换浏览器标识，`None` 用系统的
  user_agent : String?
  /// 网页自己没有铺底色时露出的颜色。macOS 上只影响滚动到头时露出的部分
  background : @scene.Rgba?
  /// 网页发消息用的名字。每个名字在网页里都有一个对象，`window.<名字>.postMessage(文字)` 会变成
  /// `Event::Message`
  channels : Array[String]
  /// 允许用桌面浏览器的开发者工具调试。Android 和鸿蒙上对整个应用生效
  debug : Bool
}

///|
/// `channels` 里的名字要是 JavaScript 标识符（字母、数字、`_`、`$`，不以数字开头），其他的不生效。
pub fn Options::new(
  javascript~ : Bool = true,
  user_agent? : String,
  background? : @scene.Rgba,
  channels~ : Array[String] = [],
  debug~ : Bool = false,
) -> Options {
  { javascript, user_agent, background, channels, debug, }
}

///|
/// 网页发生的事。
#derive(Eq, Debug)
pub(all) enum Event {
  /// 主页面开始加载
  Started(url~ : String)
  /// 主页面加载完成。服务器返回 404 这类错误页时也算完成
  Finished(url~ : String)
  /// 主页面没有加载出来：没有网络、找不到主机、证书无效等。`code` 是系统的错误码，各平台不同
  LoadFailed(url~ : String, code~ : Int32, message~ : String)
  /// 主页面的 HTTP 状态是 4xx 或 5xx
  HttpError(url~ : String, status~ : Int32)
  /// 网址、标题、进度，或能否前进后退变了，用 `WebView::url` 等方法读取
  StateChanged
  /// 网页用 `Options::channels` 里的名字发来的文字
  Message(channel~ : String, text~ : String)
  /// 网页进程意外退出，画面已经没了。调用 `WebView::reload` 恢复
  Crashed
  /// 这台设备上没有可用的 WebView，参数是原因
  Unavailable(String)
}

///|
/// 网页想在主页面打开的新地址。
pub struct NavigationRequest {
  url : String
}

///|
/// 是否让网页打开新地址。
#derive(Eq, Debug)
pub(all) enum Decision {
  Allow
  Block
}

///|
/// JavaScript 没有得到结果的原因。
#derive(Eq, Debug)
pub(all) enum ScriptError {
  /// 脚本抛出了异常或有语法错误，参数是说明。Android 和鸿蒙不报告异常，得到的是 `Null`
  Exception(String)
  /// 网页还没有建立好、已经释放，或这个平台没有 WebView
  Unavailable
}

///|
/// 一个网页。
struct WebView {
  app : @ui.App
  id : Int32
  /// 发给原生一侧的命令，`None` 时没有可用的 WebView
  mut send : ((Array[String]) -> Unit)?
  /// 在界面里放一块原生视图。测试替身没有
  hosted : Bool
  mut on_event : (WebView, Event) -> Unit
  mut on_navigate : ((NavigationRequest) -> Decision)?
  mut on_dispose : () -> Unit
  mut disposed : Bool
  mut state : State
}

///|
#derive(Eq)
priv struct State {
  url : String
  title : String
  progress : Int32
  can_go_back : Bool
  can_go_forward : Bool
  loading : Bool
}

///|
let blank : State = {
  url: "",
  title: "",
  progress: 0,
  can_go_back: false,
  can_go_forward: false,
  loading: false,
}

///|
let next_id : Ref[Int32] = Ref(0)

///|
let pages : Map[Int32, WebView] = Map([])

///|
/// 等原生一侧答复的调用。
let calls : Map[Int32, (ArrayView[String]) -> Unit] = Map([])

///|
fn fresh_id() -> Int32 {
  next_id.val += 1
  next_id.val
}

///|
fn flag(value : Bool) -> String {
  if value {
    "1"
  } else {
    "0"
  }
}

///|
/// 建立一个网页，用完调用 `dispose`。
///
/// 事件都在主线程上、当前更新结束之后交给 `on_event`。`on_navigate` 在网页想打开新地址时调用
/// （点链接、脚本跳转、重定向、`window.open`），要马上返回；应用自己的 `load_url`、`load_html`、
/// 前进、后退和刷新不会问。没有给 `on_navigate` 时，网页能打开任何网址，但打不开 `tel:`、
/// `mailto:` 这类交给其他应用的地址。
pub fn WebView::new(
  app : @ui.App,
  on_event : (WebView, Event) -> Unit,
  on_navigate? : (NavigationRequest) -> Decision,
  options~ : Options = Options::new(),
) -> WebView {
  let id = fresh_id()
  let send = if mocking.val is Some(_) { None } else { connect(app) }
  let page = {
    app,
    id,
    send,
    hosted: send is Some(_),
    on_event,
    on_navigate,
    on_dispose: () => (),
    disposed: false,
    state: blank,
  }
  pages[id] = page
  if mocking.val is Some(install) {
    install(page)
    return page
  }
  if send is None {
    app.after(0.0, _ => {
      page.emit(Unavailable("这个平台没有可用的 WebView"))
    })
    |> ignore
    return page
  }
  let create = [
    flag(options.javascript),
    flag(options.debug),
    flag(on_navigate is Some(_)),
    match options.background {
      Some(color) => hex(color)
      None => ""
    },
    options.user_agent.unwrap_or(""),
    data_dir(),
  ]
  page.command("create", create + options.channels.filter(is_identifier))
  page
}

///|
/// 同 `WebView::new`，回调在 `cx` 的实体的更新中调用。实体释放时网页一起释放。
pub fn[T] WebView::new_in(
  cx : @ui.Context[T],
  on_event : (T, WebView, Event, @ui.Context[T]) -> Unit,
  on_navigate? : (T, NavigationRequest, @ui.Context[T]) -> Decision,
  options~ : Options = Options::new(),
) -> WebView {
  let app = cx.app()
  let this = cx.weak_entity()
  let on_event = (page : WebView, event) => {
    if this.upgrade() is Some(this) {
      this.update(app, (state, cx) => on_event(state, page, event, cx))
    }
  }
  let on_navigate = on_navigate.map(decide => {
    request => {
      match this.upgrade() {
        Some(this) =>
          this.update(app, (state, cx) => decide(state, request, cx))
        None => Block
      }
    }
  })
  let page = WebView::new(app, on_event, on_navigate?, options~)
  let release = cx.on_release((_, _) => page.dispose())
  page.on_dispose = () => release.unsubscribe()
  page
}

///|
fn hex(color : @scene.Rgba) -> String {
  let byte = (value : Float) => {
    let digits = (value.clamp(min=0.0, max=1.0) * 255.0)
      .round()
      .to_int()
      .to_string(radix=16)
    if digits.length() == 1 {
      "0" + digits
    } else {
      digits
    }
  }
  byte(color.a) + byte(color.r) + byte(color.g) + byte(color.b)
}

///|
fn is_identifier(name : String) -> Bool {
  name is ['a'..<='z' | 'A'..<='Z' | '_' | '$', .. rest] &&
  rest.iter().all(c => c is ('a'..<='z' | 'A'..<='Z' | '0'..<='9' | '_' | '$'))
}

///|
fn WebView::command(
  self : WebView,
  name : String,
  arguments : Array[String],
) -> Unit {
  if !self.disposed && self.send is Some(send) {
    send([name, self.id.to_string()] + arguments)
  }
}

///|
fn WebView::emit(self : WebView, event : Event) -> Unit {
  if !self.disposed {
    self.app.update(() => (self.on_event)(self, event))
  }
}

///|
/// 原生一侧发来的事，格式见 `bridge.h`。
fn receive(fields : ArrayView[String]) -> Unit {
  guard fields is [kind, id, .. arguments] else { return }
  let id = @string.parse_int(id) catch { _ => return }
  if kind == "reply" {
    if calls.get(id) is Some(reply) {
      calls.remove(id)
      reply(arguments)
    }
    return
  }
  guard pages.get(id) is Some(page) else { return }
  let number = (text : String) => @string.parse_int(text) catch { _ => 0 }
  match (kind, arguments) {
    ("start", [url]) => page.emit(Started(url~))
    ("finish", [url]) => page.emit(Finished(url~))
    ("fail", [url, code, message]) =>
      page.emit(LoadFailed(url~, code=number(code), message~))
    ("http", [url, status]) => page.emit(HttpError(url~, status=number(status)))
    ("state", [url, title, progress, back, forward, loading]) => {
      let state = {
        url,
        title,
        progress: number(progress).clamp(min=0, max=100),
        can_go_back: back == "1",
        can_go_forward: forward == "1",
        loading: loading == "1",
      }
      if state != page.state {
        page.state = state
        page.emit(StateChanged)
      }
    }
    ("message", [channel, text]) => page.emit(Message(channel~, text~))
    ("navigate", [token, url]) =>
      page.command("decide", [token, flag(page.decide(url))])
    ("crash", _) => page.emit(Crashed)
    ("unavailable", [reason]) => page.emit(Unavailable(reason))
    _ => ()
  }
}

///|
fn WebView::decide(self : WebView, url : String) -> Bool {
  match self.on_navigate {
    Some(decide) if !self.disposed =>
      self.app.update(() => decide({ url, })) is Allow
    _ => false
  }
}

///|
/// 网页在界面里的位置。返回的元素和 `@ui.platform_view` 一样，要给出尺寸（`size`、`flex_1`、
/// `w_full` 等），可以加圆角和 `overflow_hidden`。同一个网页同时只能显示在一处。
///
/// `interactive` 为假时网页只显示，触摸留给界面。
pub fn WebView::view(self : WebView, interactive~ : Bool = true) -> @ui.Div {
  guard self.hosted && !self.disposed else { return @ui.div() }
  @ui.platform_view(
    NAME,
    "\{NAME}/\{self.id}",
    params={
      "page": Json::string(self.id.to_string()),
      "interactive": Json::boolean(interactive),
    },
    interactive~,
    on_event=(event, _, _) => {
      if event is Failed(reason) {
        self.emit(Unavailable(reason))
      }
    },
  )
}

///|
/// 打开网址。`headers` 只随这次请求发送，不包括页面里的图片和跳转后的地址。
pub fn WebView::load_url(
  self : WebView,
  url : String,
  headers~ : Array[(String, String)] = [],
) -> Unit {
  let arguments = [url]
  for header in headers {
    arguments.push(header.0)
    arguments.push(header.1)
  }
  self.command("url", arguments)
}

///|
/// 显示一段 HTML。`base_url` 是相对路径和 Cookie 所属的网址，不给时网页没有来源，读不了 Cookie
/// 和本地存储。Windows 上不支持 `base_url`，HTML 最多 2 MB。
pub fn WebView::load_html(
  self : WebView,
  html : String,
  base_url? : String,
) -> Unit {
  self.command("html", [html, base_url.unwrap_or("")])
}

///|
pub fn WebView::reload(self : WebView) -> Unit {
  self.command("reload", [])
}

///|
/// 停止加载。
pub fn WebView::stop(self : WebView) -> Unit {
  self.command("stop", [])
}

///|
pub fn WebView::go_back(self : WebView) -> Unit {
  self.command("back", [])
}

///|
pub fn WebView::go_forward(self : WebView) -> Unit {
  self.command("forward", [])
}

///|
/// 在当前页面的主框架里运行 JavaScript，最后一个表达式的值转成 JSON 交给 `reply`。没有值，或值
/// 不能表示成 JSON 时是 `Null`。网页在得到结果之前释放的，不调用 `reply`。
pub fn WebView::run_javascript(
  self : WebView,
  source : String,
  reply? : (Result[Json, ScriptError]) -> Unit,
) -> Unit {
  let reply = reply.unwrap_or(_ => ())
  if self.disposed || self.send is None {
    self.app.after(0.0, _ => reply(Err(Unavailable))) |> ignore
    return
  }
  let call = fresh_id()
  calls[call] = fields => {
    guard !self.disposed else { return }
    let result : Result[Json, ScriptError] = match fields {
      ["1", text] => Ok(@json.parse(text) catch { _ => Json::null() })
      ["0", message] => Err(Exception(message))
      _ => Err(Unavailable)
    }
    self.app.update(() => reply(result))
  }
  self.command("script", [call.to_string(), source])
}

///|
/// 当前网址，还没有加载过时是空文字。
pub fn WebView::url(self : WebView) -> String {
  self.state.url
}

///|
/// 当前页面的标题。
pub fn WebView::title(self : WebView) -> String {
  self.state.title
}

///|
/// 加载进度，0 到 100。Windows 只有 0、50 和 100。
pub fn WebView::progress(self : WebView) -> Int32 {
  self.state.progress
}

///|
pub fn WebView::is_loading(self : WebView) -> Bool {
  self.state.loading
}

///|
pub fn WebView::can_go_back(self : WebView) -> Bool {
  self.state.can_go_back
}

///|
pub fn WebView::can_go_forward(self : WebView) -> Bool {
  self.state.can_go_forward
}

///|
/// 释放网页，之后不再有事件，其他方法都不起作用。可以重复调用。
pub fn WebView::dispose(self : WebView) -> Unit {
  guard !self.disposed else { return }
  self.command("dispose", [])
  self.disposed = true
  pages.remove(self.id)
  let on_dispose = self.on_dispose
  self.on_event = (_, _) => ()
  self.on_navigate = None
  self.on_dispose = () => ()
  on_dispose()
}
