// 和原生一侧的连接。命令和事件都是一串文字，格式见 `bridge.h`。
//
// - macOS、iOS、Windows：C 代码直接执行命令，事件经消息流送回；
// - Android、鸿蒙：经宿主的消息通道，由插件的 Java、ArkTS 代码执行；
// - Linux：宿主不支持原生视图，没有 WebView。

///|
#borrow(data)
extern "C" fn native_perform(data : Bytes) -> Unit = "moonbow_webview_command"

///|
extern "C" fn native_events() -> @background.Stream = "moonbow_webview_events"

///|
/// Windows 要求在回调返回之前决定是否放行。`ask` 的参数是网页编号，网址用 `native_asked` 取。
#borrow(call)
#owned(ask)
extern "C" fn native_install_ask(
  call : FuncRef[((Int32) -> Bool, Int32) -> Bool],
  ask : (Int32) -> Bool,
) -> Unit = "moonbow_webview_install_ask"

///|
extern "C" fn native_asked() -> Bytes = "moonbow_webview_asked"

///|
let connected : Ref[Bool] = Ref(false)

///|
/// 发送命令的函数，第一次调用时接好事件的来源。没有可用的 WebView 时返回 `None`。
fn connect(app : @ui.App) -> ((Array[String]) -> Unit)? {
  if @host.MACOS || @host.IOS || @host.WINDOWS {
    if !connected.val {
      connected.val = true
      app.listen(native_events(), (data, _) => receive(unpack(data)))
      native_install_ask((ask, id) => ask(id), id => {
        match pages.get(id) {
          Some(page) => page.decide(@utf8.decode_lossy(native_asked()))
          None => false
        }
      })
    }
    Some(fields => native_perform(pack(fields)))
  } else if @host.ANDROID || @host.OHOS {
    let channel : @channel.MessageChannel = MessageChannel(NAME)
    if !connected.val {
      connected.val = true
      channel.set_handler(
        Some(value => {
          if value is List(items) {
            receive(
              items.map(item => if item is String(text) { text } else { "" }),
            )
          }
          Ok(Null)
        }),
      )
    }
    Some(fields => {
      channel.send(List(fields.map(field => String(field))), _ => ()) |> ignore
    })
  } else {
    None
  }
}

///|
/// 每个字段是 4 字节小端长度，后面跟 UTF-8。
fn pack(fields : ArrayView[String]) -> Bytes {
  let out = @buffer.Buffer()
  for field in fields {
    let text = @utf8.encode(field)
    out.write_int_le(text.length())
    out.write_bytesview(text)
  }
  out.to_bytes()
}

///|
fn unpack(data : Bytes) -> Array[String] {
  let fields = []
  for start = 0; start + 4 <= data.length(); {
    let size = data[start].to_int() |
      (data[start + 1].to_int() << 8) |
      (data[start + 2].to_int() << 16) |
      (data[start + 3].to_int() << 24)
    let end = start + 4 + size
    fields.push(@utf8.decode_lossy(data[start + 4:end]))
    continue end
  }
  fields
}

///|
/// Windows 存放 Cookie、缓存等网页数据的目录，其他系统自己管理。
fn data_dir() -> String {
  if @host.WINDOWS {
    "\{@paths.cache_dir()}\\WebView2" catch {
      _ => ""
    }
  } else {
    ""
  }
}
