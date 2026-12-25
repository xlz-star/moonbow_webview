// 浏览器宿主不支持原生视图。留着空实现，共享界面里导入这个包时网页版仍能构建。

///|
fn connect(_app : @ui.App) -> ((Array[String]) -> Unit)? {
  None
}

///|
fn data_dir() -> String {
  ""
}
