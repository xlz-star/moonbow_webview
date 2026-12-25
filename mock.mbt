// 测试替身：不建立真的网页，由测试决定网页发生什么。

///|
let mocking : Ref[((WebView) -> Unit)?] = Ref(None)

///|
/// 代替真网页的替身，由 `mock` 交给测试。
pub struct MockPage {
  priv page : WebView
  /// 应用打开过的网址，按次序
  urls : Array[String]
  /// 应用显示过的 HTML，按次序
  htmls : Array[String]
  /// 其他命令的名字：`reload`、`stop`、`back`、`forward`、`dispose`
  commands : Array[String]
  priv mut on_script : (String) -> Result[Json, ScriptError]
}

///|
/// 之后建立的网页都换成替身，每个交给 `handler` 一次。替身的 `view` 是空元素；`set_cookie`、
/// `cookies` 这时得到失败和空列表。测试结束时调用 `unmock`。
pub fn mock(handler : (MockPage) -> Unit) -> Unit {
  mocking.val = Some(page => {
    let mock = MockPage::{
      page,
      urls: [],
      htmls: [],
      commands: [],
      on_script: _ => Ok(Json::null()),
    }
    page.send = Some(fields => mock.perform(fields))
    handler(mock)
  })
}

///|
/// 恢复成真的网页。
pub fn unmock() -> Unit {
  mocking.val = None
}

///|
fn MockPage::perform(self : MockPage, fields : ArrayView[String]) -> Unit {
  match fields {
    ["url", _, url, ..] => self.urls.push(url)
    ["html", _, html, ..] => self.htmls.push(html)
    ["script", _, call, source] => {
      let fields = match (self.on_script)(source) {
        Ok(value) => ["reply", call, "1", value.stringify()]
        Err(Exception(message)) => ["reply", call, "0", message]
        Err(Unavailable) => ["reply", call]
      }
      self.page.app.after(0.0, _ => receive(fields)) |> ignore
    }
    [name, ..] => self.commands.push(name)
    [] => ()
  }
}

///|
/// 让网页发生一件事。
pub fn MockPage::emit(self : MockPage, event : Event) -> Unit {
  self.page.emit(event)
}

///|
/// 改变网页的状态，应用收到 `StateChanged`。没给的保持不变。
pub fn MockPage::set_state(
  self : MockPage,
  url? : String,
  title? : String,
  progress? : Int32,
  can_go_back? : Bool,
  can_go_forward? : Bool,
  loading? : Bool,
) -> Unit {
  let old = self.page.state
  self.page.state = {
    url: url.unwrap_or(old.url),
    title: title.unwrap_or(old.title),
    progress: progress.unwrap_or(old.progress),
    can_go_back: can_go_back.unwrap_or(old.can_go_back),
    can_go_forward: can_go_forward.unwrap_or(old.can_go_forward),
    loading: loading.unwrap_or(old.loading),
  }
  self.page.emit(StateChanged)
}

///|
/// 网页想打开 `url`，返回应用的决定。应用没有给 `on_navigate` 时是 `Allow`。
pub fn MockPage::navigate(self : MockPage, url : String) -> Decision {
  if self.page.on_navigate is None || self.page.decide(url) {
    Allow
  } else {
    Block
  }
}

///|
/// 设定 `run_javascript` 的结果，默认是 `Null`。
pub fn MockPage::on_script(
  self : MockPage,
  run : (String) -> Result[Json, ScriptError],
) -> Unit {
  self.on_script = run
}
