import { common } from '@kit.AbilityKit'
import { BuilderNode, ComponentContent, FrameNode, NodeController, UIContext } from '@kit.ArkUI'
import { webview } from '@kit.ArkWeb'
import { ChannelValue } from '../../GPUICodec'
import { GPUIMessenger } from '../../GPUIMessenger'
import { GPUIPlatformView, GPUIPlatformViews } from '../../GPUIPlatformViews'
import { GPUIPlugin, GPUIPluginBinding } from '../../GPUIPlugin'

// 鸿蒙的 ArkWeb。命令和事件的格式见 bridge.h，经同名的消息通道收发。
//
// Web 组件的寿命跟着所在的节点树。为了让网页在界面里的位置来去时照常存在，它建在自己的
// BuilderNode 里，界面里的位置（WebSlot）只是把这个节点挂上去。

const NAME = 'xlz-star/moonbow_webview'
const LOADABLE = ['http:', 'https:', 'about:', 'data:', 'blob:', 'javascript:']

const pages = new Map<string, Page>()
// 各网页当前在界面里的位置。它可能比建立网页的命令先到
const holders = new Map<string, Holder>()
let ability: common.UIAbilityContext | undefined

function emit(fields: string[]): void {
  const value: ChannelValue = fields
  GPUIMessenger.shared().send(NAME, value).catch((error: Error) => {
    console.error(`${NAME}: 事件 ${fields[0]} 没有送到：${error.message}`)
  })
}

function flag(value: boolean): string {
  return value ? '1' : '0'
}

function loadable(url: string): boolean {
  const lower = url.toLowerCase()
  return LOADABLE.some((scheme) => lower.startsWith(scheme))
}

// 网页里的 window.<名字>
class Port {
  private readonly page: string
  private readonly name: string

  constructor(page: string, name: string) {
    this.page = page
    this.name = name
  }

  postMessage(text: Object): void {
    emit(['message', this.page, this.name, String(text)])
  }
}

// 网页要用户输入一段文字（prompt）
class Question {
  readonly message: string
  readonly answer: (text: string | null) => void
  text: string

  constructor(message: string, text: string, answer: (text: string | null) => void) {
    this.message = message
    this.text = text
    this.answer = answer
  }
}

@Component
struct QuestionDialog {
  private question: Question = new Question('', '', () => {})

  build() {
    Column({ space: 16 }) {
      Text(this.question.message)
        .fontSize(16)
        .fontColor($r('sys.color.font_primary'))
        .width('100%')
      TextInput({ text: this.question.text })
        .defaultFocus(true)
        .onChange((value: string) => { this.question.text = value })
      Row() {
        Button($r('sys.string.general_cancel'), { buttonStyle: ButtonStyleMode.TEXTUAL })
          .layoutWeight(1)
          .onClick(() => this.question.answer(null))
        Button($r('sys.string.general_confirm'), { buttonStyle: ButtonStyleMode.TEXTUAL })
          .layoutWeight(1)
          .onClick(() => this.question.answer(this.question.text))
      }
    }
    .padding(24)
    .width('100%')
  }
}

@Builder
function questionBuilder(question: Question) {
  QuestionDialog({ question: question })
}

class Page {
  readonly id: string
  readonly controller: webview.WebviewController = new webview.WebviewController()
  readonly script: boolean
  readonly background: number | undefined
  private readonly options: string[]
  private readonly asks: boolean
  private node?: BuilderNode<[Page]>
  private context?: UIContext
  private ready: boolean = false
  private queue: Array<() => void> = []
  private token: number = 0
  private asked: Map<string, string> = new Map()
  private title: string = ''
  private progress: number = 0
  private loading: boolean = false
  // 没有加载出来的网址。系统会显示错误页，它的开始和完成也用这个网址报告
  private failed?: string
  // 正在加载的网址，和没加载完就被它顶掉的上一个。系统随后还会报告上一个加载完成
  private current: string = ''
  private replaced?: string
  // 正在显示应用给的 HTML 时，它的来源。系统在事件里报告的是把内容拼成的 data: 网址
  private base?: string

  constructor(id: string, options: string[]) {
    this.id = id
    this.options = options
    this.script = options[0] === '1'
    this.asks = options[2] === '1'
    this.background = options[3].length > 0 ? parseInt(options[3], 16) : undefined
    if (options[1] === '1') webview.WebviewController.setWebDebuggingAccess(true)
  }

  frame(context: UIContext): FrameNode | null {
    this.context = context
    if (this.node === undefined) {
      this.node = new BuilderNode<[Page]>(context)
      this.node.build(wrapBuilder<[Page]>(webBuilder), this)
    }
    return this.node.getFrameNode()
  }

  dispose(): void {
    this.queue = []
    this.asked.clear()
    this.node?.dispose()
    this.node = undefined
  }

  // 控制器和组件关联之后才能用，之前的命令先排队
  perform(name: string, args: string[]): void {
    if (this.ready) this.execute(name, args)
    else this.queue.push(() => this.execute(name, args))
  }

  attached(): void {
    this.ready = true
    if (this.options[4].length > 0) this.controller.setCustomUserAgent(this.options[4])
    for (const name of this.options.slice(6)) {
      this.controller.registerJavaScriptProxy(new Port(this.id, name), name, ['postMessage'])
    }
    const queue = this.queue
    this.queue = []
    for (const action of queue) action()
  }

  private execute(name: string, args: string[]): void {
    try {
      this.run(name, args)
    } catch (error) {
      if (name === 'script') emit(['reply', args[0]])
      else if (name === 'url' || name === 'html') emit(['fail', this.id, name === 'url' ? args[0] : 'about:blank', '0', String(error)])
    }
  }

  private run(name: string, args: string[]): void {
    const controller = this.controller
    if (name === 'url' || name === 'html' || name === 'reload') this.failed = undefined
    if (name === 'url') {
      this.base = undefined
      const headers: Array<webview.WebHeader> = []
      for (let i = 1; i + 1 < args.length; i += 2) {
        headers.push({ headerKey: args[i], headerValue: args[i + 1] })
      }
      controller.loadUrl(args[0], headers)
    } else if (name === 'html') {
      this.base = args[1].length > 0 ? args[1] : 'about:blank'
      controller.loadData(args[0], 'text/html', 'UTF-8', this.base, this.base)
    } else if (name === 'reload') {
      controller.refresh()
    } else if (name === 'stop') {
      controller.stop()
    } else if (name === 'back') {
      controller.backward()
    } else if (name === 'forward') {
      controller.forward()
    } else if (name === 'decide') {
      const url = this.asked.get(args[0])
      this.asked.delete(args[0])
      if (url === undefined || args[1] !== '1') return
      // 原来的跳转已经取消，重新打开时补上来源页
      const from = controller.getUrl()
      const headers: Array<webview.WebHeader> = []
      if (from.startsWith('http')) headers.push({ headerKey: 'Referer', headerValue: from })
      controller.loadUrl(url, headers)
    } else if (name === 'clear_cache') {
      controller.removeCache(true)
    } else if (name === 'script') {
      controller.runJavaScript(args[1]).then((value: string) => {
        emit(['reply', args[0], '1', value ?? 'null'])
      }, () => emit(['reply', args[0]]))
    }
  }

  private state(): void {
    if (!this.ready) return
    try {
      emit(['state', this.id, this.controller.getUrl(), this.title, String(this.progress),
        flag(this.controller.accessBackward()), flag(this.controller.accessForward()), flag(this.loading)])
    } catch (error) {
      // 正在释放，没有状态可报
    }
  }

  // 返回时就要决定，所以先取消，问过之后再重新打开。提交表单的跳转系统不经过这里
  override(request: WebResourceRequest): boolean {
    const url = request.getRequestUrl()
    if (!request.isMainFrame() || !this.asks) return !loadable(url)
    const token = String(++this.token)
    this.asked.set(token, url)
    emit(['navigate', this.id, token, url])
    return true
  }

  private shown(url: string): string {
    return this.base !== undefined && url.startsWith('data:') ? this.base : url
  }

  started(url: string): void {
    if (url === this.failed) return
    this.failed = undefined
    this.replaced = this.loading && this.current !== url ? this.current : undefined
    this.current = url
    this.loading = true
    this.progress = 0
    emit(['start', this.id, this.shown(url)])
    this.state()
  }

  finished(url: string): void {
    if (url === this.replaced) {
      this.replaced = undefined
      return
    }
    this.loading = false
    if (url === this.failed) this.failed = undefined
    else emit(['finish', this.id, this.shown(url)])
    this.state()
  }

  error(request: WebResourceRequest, error: WebResourceError): void {
    if (!request.isMainFrame()) return
    this.failed = request.getRequestUrl()
    this.loading = false
    emit(['fail', this.id, request.getRequestUrl(), String(error.getErrorCode()), error.getErrorInfo()])
  }

  httpError(request: WebResourceRequest, response: WebResourceResponse): void {
    if (request.isMainFrame()) emit(['http', this.id, request.getRequestUrl(), String(response.getResponseCode())])
  }

  setTitle(title: string): void {
    this.title = title
    this.state()
  }

  setProgress(progress: number): void {
    this.progress = progress
    this.state()
  }

  moved(): void {
    this.state()
  }

  crashed(): void {
    this.loading = false
    emit(['crash', this.id])
  }

  // 系统不替应用弹出网页的提示框，不处理的话网页直接得到默认答复
  alert(message: string, result: JsResult): boolean {
    this.context?.showAlertDialog({
      message: message,
      confirm: { value: $r('sys.string.general_confirm'), action: () => result.handleConfirm() },
      cancel: () => result.handleConfirm()
    })
    return this.context !== undefined
  }

  confirm(message: string, result: JsResult): boolean {
    this.context?.showAlertDialog({
      message: message,
      primaryButton: { value: $r('sys.string.general_cancel'), action: () => result.handleCancel() },
      secondaryButton: { value: $r('sys.string.general_confirm'), action: () => result.handleConfirm() },
      cancel: () => result.handleCancel()
    })
    return this.context !== undefined
  }

  prompt(message: string, value: string, result: JsResult): boolean {
    const context = this.context
    if (context === undefined) return false
    const action = context.getPromptAction()
    let answered = false
    let content: ComponentContent<Question> | undefined = undefined
    const answer = (text: string | null): void => {
      if (answered) return
      answered = true
      if (text === null) result.handleCancel()
      else result.handlePromptConfirm(text)
      if (content !== undefined) action.closeCustomDialog(content)
    }
    content = new ComponentContent<Question>(context, wrapBuilder<[Question]>(questionBuilder),
      new Question(message, value, answer))
    action.openCustomDialog(content, { alignment: DialogAlignment.Center, onWillDisappear: () => answer(null) })
      .catch(() => answer(null))
    return true
  }
}

@Builder
function webBuilder(page: Page) {
  // 同步渲染：网页和其他组件一起合成，外层的裁剪、圆角、透明度才对它生效
  Web({ src: '', controller: page.controller, renderMode: RenderMode.SYNC_RENDER })
    .width('100%')
    .height('100%')
    .backgroundColor(page.background)
    .javaScriptAccess(page.script)
    .domStorageAccess(true)
    .fileAccess(false)
    .metaViewport(true)
    .onControllerAttached(() => page.attached())
    .onOverrideUrlLoading((request: WebResourceRequest) => page.override(request))
    .onPageBegin((event) => page.started(event.url))
    .onPageEnd((event) => page.finished(event.url))
    .onErrorReceive((event) => page.error(event.request, event.error))
    .onHttpErrorReceive((event) => page.httpError(event.request, event.response))
    .onTitleReceive((event) => page.setTitle(event.title))
    .onProgressChange((event) => page.setProgress(event.newProgress))
    .onRefreshAccessedHistory(() => page.moved())
    .onRenderExited(() => page.crashed())
    .onAlert((event) => page.alert(event.message, event.result))
    .onConfirm((event) => page.confirm(event.message, event.result))
    .onPrompt((event) => page.prompt(event.message, event.value, event.result))
}

class Holder extends NodeController {
  page?: Page

  makeNode(context: UIContext): FrameNode | null {
    return this.page === undefined ? null : this.page.frame(context)
  }
}

// 网页在界面里的位置。
@Component
struct WebSlot {
  @ObjectLink view: GPUIPlatformView
  private readonly holder: Holder = new Holder()

  aboutToAppear(): void {
    const id = this.view.stringParam('page', '')
    this.holder.page = pages.get(id)
    holders.set(id, this.holder)
    this.view.ready()
  }

  aboutToDisappear(): void {
    const id = this.view.stringParam('page', '')
    if (holders.get(id) === this.holder) holders.delete(id)
  }

  build() {
    NodeContainer(this.holder)
      .width('100%')
      .height('100%')
  }
}

@Builder
function slotBuilder(view: GPUIPlatformView) {
  WebSlot({ view: view })
}

function create(id: string, options: string[]): void {
  const page = new Page(id, options)
  pages.set(id, page)
  // 不等显示就开始加载。取不到界面环境时，第一次显示时再建立
  try {
    const context = ability?.windowStage.getMainWindowSync().getUIContext()
    if (context !== undefined) page.frame(context)
  } catch (error) {
    console.warn(`${NAME}: 网页等到显示时才加载：${String(error)}`)
  }
  const holder = holders.get(id)
  if (holder !== undefined) {
    holder.page = page
    holder.rebuild()
  }
}

async function shared(name: string, args: string[]): Promise<void> {
  const call = args[0]
  try {
    webview.WebviewController.initializeWebEngine()
    if (name === 'cookie_set') {
      await webview.WebCookieManager.configCookie(args[1], args[2], false, true)
      emit(['reply', call, '1'])
    } else if (name === 'cookie_get') {
      const reply = ['reply', call, '1']
      const all = await webview.WebCookieManager.fetchCookie(args[1])
      for (const item of all.split(';')) {
        const cookie = item.trim()
        if (cookie.length === 0) continue
        const split = cookie.indexOf('=')
        reply.push(split < 0 ? '' : cookie.substring(0, split), cookie.substring(split + 1))
      }
      emit(reply)
    } else {
      webview.WebStorage.deleteAllData()
      // 缓存只能通过网页清，清的是整个应用的
      const page: Page | undefined = Array.from(pages.values())[0]
      page?.perform('clear_cache', [])
      await webview.WebCookieManager.clearAllCookies()
      emit(['reply', call, '1'])
    }
  } catch (error) {
    emit(name === 'cookie_set' ? ['reply', call, '0'] : ['reply', call])
  }
}

export class MoonbowWebViewPlugin implements GPUIPlugin {
  readonly name: string = 'MoonbowWebViewPlugin'

  onAttach(binding: GPUIPluginBinding): void {
    ability = binding.context
    binding.messenger.setMessageHandler(NAME, async (value: ChannelValue): Promise<ChannelValue> => {
      const fields = value as string[]
      const name = fields[0]
      const id = fields[1]
      const args = fields.slice(2)
      if (id === '0') {
        shared(name, args)
      } else if (name === 'create') {
        create(id, args)
      } else if (name === 'dispose') {
        pages.get(id)?.dispose()
        pages.delete(id)
      } else {
        pages.get(id)?.perform(name, args)
      }
      return null
    })
    GPUIPlatformViews.shared().register(NAME, wrapBuilder(slotBuilder))
  }
}
