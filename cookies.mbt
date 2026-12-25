// Cookie 和网页数据。应用里的所有网页共用一份。

///|
/// 要写入的 Cookie。
pub(all) struct Cookie {
  name : String
  value : String
  /// 不给时只发给写入时那个网址的主机
  domain : String?
  path : String
  secure : Bool
  /// 网页里的脚本读不到
  http_only : Bool
  /// 多少秒之后过期，不给时应用退出后失效
  max_age : Int64?
}

///|
pub fn Cookie::new(
  name : String,
  value : String,
  domain? : String,
  path~ : String = "/",
  secure~ : Bool = false,
  http_only~ : Bool = false,
  max_age? : Int64,
) -> Cookie {
  { name, value, domain, path, secure, http_only, max_age, }
}

///|
/// 名字和值不能带控制字符、分号；名字不能空，也不能带等号。
fn Cookie::is_valid(self : Cookie) -> Bool {
  let plain = (text : String) => {
    text.iter().all(c => c >= ' ' && c != ';' && c != '\u007F')
  }
  self.name != "" &&
  !self.name.contains("=") &&
  plain(self.name) &&
  plain(self.value) &&
  plain(self.domain.unwrap_or("")) &&
  plain(self.path)
}

///|
/// `Set-Cookie` 响应头的写法。
fn Cookie::header(self : Cookie) -> String {
  let parts = ["\{self.name}=\{self.value}", "Path=\{self.path}"]
  if self.domain is Some(domain) {
    parts.push("Domain=\{domain}")
  }
  if self.max_age is Some(seconds) {
    parts.push("Max-Age=\{seconds}")
  }
  if self.secure {
    parts.push("Secure")
  }
  if self.http_only {
    parts.push("HttpOnly")
  }
  parts.join("; ")
}

///|
/// 发一条不属于某个网页的命令。没有可用的 WebView 时交给 `reply` 空的答复。
fn call(
  app : @ui.App,
  name : String,
  arguments : Array[String],
  reply : (ArrayView[String]) -> Unit,
) -> Unit {
  let send = if mocking.val is Some(_) { None } else { connect(app) }
  match send {
    Some(send) => {
      let id = fresh_id()
      calls[id] = fields => app.update(() => reply(fields))
      send([name, "0", id.to_string()] + arguments)
    }
    None => app.after(0.0, _ => reply([])) |> ignore
  }
}

///|
/// 写入 Cookie，之后打开 `url` 所在的网站会带上它。结果交给 `done`，内容不合法或系统拒绝时是
/// `false`。要在打开网页之前写好，就在 `done` 里再调用 `load_url`。
pub fn set_cookie(
  app : @ui.App,
  url : String,
  cookie : Cookie,
  done~ : (Bool) -> Unit = _ => (),
) -> Unit {
  guard cookie.is_valid() else {
    app.after(0.0, _ => done(false)) |> ignore
    return
  }
  call(
    app,
    "cookie_set",
    [
      url,
      cookie.header(),
      cookie.name,
      cookie.value,
      cookie.domain.unwrap_or(""),
      cookie.path,
      flag(cookie.secure),
      flag(cookie.http_only),
      match cookie.max_age {
        Some(seconds) => seconds.to_string()
        None => ""
      },
    ],
    reply => done(reply is ["1", ..]),
  )
}

///|
/// 读出打开 `url` 时会带上的 Cookie 的名字和值，包括脚本读不到的。
pub fn cookies(
  app : @ui.App,
  url : String,
  done : (Array[(String, String)]) -> Unit,
) -> Unit {
  call(app, "cookie_get", [url], reply => {
    let found = []
    if reply is ["1", .. pairs] {
      for i = 0; i + 1 < pairs.length(); i = i + 2 {
        found.push((pairs[i], pairs[i + 1]))
      }
    }
    done(found)
  })
}

///|
/// 清掉所有网页的 Cookie、缓存和本地存储，例如退出登录时。已经打开的页面不受影响，要自己刷新。
pub fn clear_data(app : @ui.App, done~ : () -> Unit = () => ()) -> Unit {
  call(app, "clear", [], _ => done())
}
