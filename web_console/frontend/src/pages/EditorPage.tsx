import { sharedReportSettings, updateNodeConfiguration } from '../utils/reportSettings'
import { isAxiosError } from 'axios'
import { useCallback, useEffect, useMemo, useRef, useState } from 'react'
import { useParams, useNavigate, useSearchParams } from 'react-router-dom'
import {
  ReactFlow,
  Background,
  Controls,
  MiniMap,
  addEdge,
  useNodesState,
  useEdgesState,
  Node, Edge, Connection,
  Panel,
  MarkerType,
  ReactFlowInstance,
  SelectionMode,
} from '@xyflow/react'
import '@xyflow/react/dist/style.css'

import StreamNode  from '../nodes/StreamNode'
import ModelNode   from '../nodes/ModelNode'
import ROINode     from '../nodes/ROINode'
import LogicNode   from '../nodes/LogicNode'
import ReportNode  from '../nodes/ReportNode'
import GlobalLogicNode from '../nodes/GlobalLogicNode'

import { useROIStore, type Zone } from '../store/roiStore'
import { useConsoleStore } from '../store/consoleStore'
import { useEditorStore }  from '../store/editorStore'
import { graphToConfig }   from '../utils/graphToConfig'
import { configToGraph }   from '../utils/configToGraph'
import { saveLastConfig }  from '../utils/lastConfig'
import { validateModelId } from '../utils/modelId'
import { requiresModelLabels } from '../models/capabilities'
import {
  apiErrorMessage, fetchConfig, saveConfig, saveConfigFile, deleteConfigFile,
  fetchConfigFiles, loadConfigFile, fetchAppLogics, fetchAssets, fetchConnections,
} from '../api/client'
import GlobalSettingsPanel, { GlobalSettingsData, DEFAULT_GLOBAL_SETTINGS } from '../components/GlobalSettingsPanel'
import NodeConfigPanel from '../components/NodeConfigPanel'
import ConfigPreviewPanel from '../components/ConfigPreviewPanel'
import AppIntegrationModal from '../components/AppIntegrationModal'
import {
  inferenceRoiConfig,
  inferenceRoiContainsPoint,
  inferenceRoiRestrictsResults,
} from '../models/inferenceRoi'
import './EditorPage.css'
import { configSignature, useAutoSync } from '../hooks/useAutoSync'
import ConfigSyncNotice from '../components/ConfigSyncNotice'

const RIGHT_PANEL_STORAGE_KEY = 'rk3588.editor.rightPanelWidth'
const BOTTOM_PANEL_STORAGE_KEY = 'rk3588.editor.bottomPanelHeight'
const BOTTOM_PANEL_MODE_KEY = 'rk3588.editor.bottomPanelMode'
const RIGHT_PANEL_DEFAULT = 360
const RIGHT_PANEL_MIN = 260
const RIGHT_PANEL_MAX = 900
const BOTTOM_PANEL_DEFAULT = 150
const BOTTOM_PANEL_MIN = 34
const BOTTOM_PANEL_MAX = 900

async function readBoardConfig(app: string, path: string) {
  if (path === 'assets/config.json') return fetchConfig(app)
  try { return await loadConfigFile(app, path) }
  catch (error) {
    if (isAxiosError(error) && error.response?.status === 404) return null
    throw error
  }
}

function openDialog(element: HTMLDialogElement | null) {
  if (element && !element.open) element.showModal()
}

function storedPanelSize(key: string, fallback: number, min: number, max: number): number {
  try {
    const value = Number(window.localStorage.getItem(key))
    return Number.isFinite(value) && value > 0
      ? Math.min(max, Math.max(min, value))
      : fallback
  } catch {
    return fallback
  }
}

function savePanelSize(key: string, value: number) {
  try {
    window.localStorage.setItem(key, String(Math.round(value)))
  } catch {
    // 隐私模式禁用 localStorage 时仍允许本次页面正常拖拽。
  }
}

// ── Node types (defined outside component → stable reference) ──
const nodeTypes = {
  stream: StreamNode,
  model:  ModelNode,
  roi:    ROINode,
  logic:  LogicNode,
  report: ReportNode,
  globalLogic: GlobalLogicNode,
}

// ── Edge color by handle ──
const EDGE_COLORS: Record<string, string> = {
  'stream-out': '#3b82f6',
  'roi-out':    '#f97316',
  'logic-out':  '#a855f7',
  'report-out': '#ef4444',
  'global-out': '#06b6d4',
}

// ── Palette chip definitions ──
const PALETTE_NODES = [
  { type: 'stream', label: '视频流',   icon: '◈', cls: 'stream' },
  { type: 'model',  label: 'YOLO推理', icon: '🧠', cls: 'model'  },
  { type: 'roi',    label: '业务ROI',  icon: '◆', cls: 'roi'    },
  { type: 'logic',  label: '逻辑函数', icon: '⚡', cls: 'logic'  },
  { type: 'report', label: '上报配置', icon: '📤', cls: 'report' },
  { type: 'globalLogic', label: '全局逻辑', icon: '⬡', cls: 'global-logic' },
] as const

// 切到 RTSP / 新建视频流节点时的默认地址
const DEFAULT_RTSP_URL = 'rtsp://admin:jndxc301@192.168.2.150/Streaming/Channels/101'

// ── Default node data when dropped ──
const NODE_DEFAULTS: Record<string, Record<string, unknown>> = {
  stream: { src_type: 'rtsp', url: DEFAULT_RTSP_URL, video_enc: 'h264', channel_id: 0 },
  model:  { id: 'model_0', enable: true, model_type: 'yolov8_det',
            model_path: '', label_path: '', obj_thresh: 0.3, nms_thresh: 0.45,
            detect_classes: [], npu_core: -1 },
  roi:    {},
  logic:  { logic: '' },
  report: {
    report_policy: {
      enabled: true,
      deliveries: [{
        id: 'delivery_default', enabled: true, connection_id: '',
        contract_id: '', contract_revision: '', media: [],
      }],
      image_overlay: 'custom', video_overlay: 'custom',
      video_pre_sec: 3, video_post_sec: 3, video_fps: 15, merge_window_sec: 5,
    },
  },
  globalLogic: {
    enable: true,
    logic: '',
    poll_interval_ms: 200,
    logic_parameters: {},
  },
}

let _uid = 0
const uid = (p: string) => `${p}-${++_uid}-${Date.now()}`

const nextModelBusinessId = (nodes: Node[]): string => {
  const used = new Set(nodes
    .filter(node => node.type === 'model')
    .map(node => String((node.data as Record<string, unknown>).id ?? '').trim())
    .filter(Boolean))
  let index = 0
  while (used.has(`model_${index}`)) index++
  return `model_${index}`
}

const channelInputForLogic = (
  logicNode: Node,
  nodes: Node[],
  edges: Edge[],
): { channelId: number; logic: string } | null => {
  if (logicNode.type === 'stream') return { channelId: Number(logicNode.data.channel_id ?? 0), logic: '' }
  const logicInput = edges.find(edge =>
    edge.target === logicNode.id && edge.targetHandle === 'logic-in')
  const upstream = logicInput ? nodes.find(node => node.id === logicInput.source) : null
  const stream = upstream?.type === 'stream'
    ? upstream
    : upstream?.type === 'model'
      ? (() => {
          const streamEdge = edges.find(edge =>
            edge.target === upstream.id && edge.targetHandle === 'stream-in')
          return streamEdge ? nodes.find(node => node.id === streamEdge.source) : null
        })()
      : null
  if (stream?.type !== 'stream') return null
  return {
    channelId: Number((stream.data as Record<string, unknown>).channel_id ?? 0),
    logic: String((logicNode.data as Record<string, unknown>).logic ?? ''),
  }
}

type ReportConfigPreview = { json: string; path: string }

const reportConfigPreviewForNode = (
  reportNode: Node,
  nodes: Node[],
  edges: Edge[],
  config: Record<string, unknown>,
): ReportConfigPreview | null => {
  const incoming = edges.find(edge =>
    edge.target === reportNode.id && edge.targetHandle === 'report-in')
  const source = incoming ? nodes.find(node => node.id === incoming.source) : null
  if (!source) return null

  const globalConfig = config.global && typeof config.global === 'object'
    && !Array.isArray(config.global)
    ? config.global as Record<string, unknown> : {}

  if (source.type === 'globalLogic') {
    const instanceId = String((source.data as Record<string, unknown>).instance_id ?? '')
    const entries = Array.isArray(globalConfig.global_logics)
      ? globalConfig.global_logics as Record<string, unknown>[] : []
    const entry = entries.find(item => String(item.instance_id ?? '') === instanceId)
    if (!entry) return null

    const fragment: Record<string, unknown> = {
      instance_id: entry.instance_id,
      logic: entry.logic,
      report_policy: entry.report_policy,
    }
    for (const key of ['media_source_channel_id', 'event_video']) {
      if (entry[key] != null) fragment[key] = entry[key]
    }
    return {
      json: JSON.stringify(fragment, null, 2),
      path: `global.global_logics[instance_id="${instanceId}"]`,
    }
  }

  if (source.type !== 'logic') return null
  const sourceInput = channelInputForLogic(source, nodes, edges)
  if (!sourceInput) return null
  const channels = Array.isArray(config.channels)
    ? config.channels as Record<string, unknown>[] : []
  const entry = channels.find(item => Number(item.id) === sourceInput.channelId)
  if (!entry) return null
  return {
    json: JSON.stringify({
      id: entry.id,
      logic: entry.logic,
      report_policy: entry.report_policy,
    }, null, 2),
    path: `channels[id=${sourceInput.channelId}]`,
  }
}

// 'assets/config.json' → 'config.json'
const cfgBase = (p: string): string => p.split('/').pop() ?? p
// 由当前文件名推一个「另存为」默认名：config.json → config_copy.json
const suggestCopyName = (p: string): string => {
  const base = cfgBase(p)
  const stem = base.toLowerCase().endsWith('.json') ? base.slice(0, -5) : base
  return `${stem}_copy.json`
}

// ── 撤销/恢复 历史快照 ──
type HistorySnap = {
  nodes: Node[]
  edges: Edge[]
  roi: Record<string, Zone[]>
  gs: GlobalSettingsData
}
// 计算签名(只取实质内容, 忽略 selected/dragging 等, 避免选中节点也记历史)
const histSig = (s: HistorySnap): string => JSON.stringify({
  n: s.nodes.map(n => ({ i: n.id, t: n.type, x: Math.round(n.position.x), y: Math.round(n.position.y), d: n.data })),
  e: s.edges.map(e => ({ i: e.id, s: e.source, t: e.target, sh: e.sourceHandle ?? null, th: e.targetHandle ?? null })),
  r: s.roi, g: s.gs,
})

export default function EditorPage() {
  const { appName }    = useParams<{ appName: string }>()
  const [searchParams] = useSearchParams()
  const configParam    = searchParams.get('config')   // 由 AppsPage「启动配置」带入的目标配置文件名
  const navigate       = useNavigate()
  const setAppName     = useEditorStore(s => s.setAppName)
  const loadAssets     = useEditorStore(s => s.loadAssets)
  const assets         = useEditorStore(s => s.assets)
  const assetsForApp   = useEditorStore(s => s.assetsForApp)
  const assetsStatus   = useEditorStore(s => s.assetsStatus)
  const loadDeliveryConnections = useEditorStore(s => s.loadDeliveryConnections)
  const setGlobalMaxFps = useEditorStore(s => s.setGlobalMaxFps)
  const dirty          = useEditorStore(s => s.dirty)       // 有未保存改动（也供侧边栏导航拦截）
  const setDirty       = useEditorStore(s => s.setDirty)

  const [nodes, setNodes, onNodesChange] = useNodesState<Node>([])
  const [edges, setEdges, onEdgesChange] = useEdgesState<Edge>([])
  const [rfInstance, setRfInstance]      = useState<ReactFlowInstance<Node, Edge> | null>(null)
  // 原生拖放的自定义 MIME 数据在部分浏览器/远程桌面环境中可能丢失，
  // 使用 ref 保存本次拖动的节点类型作为可靠后备。
  const dragNodeTypeRef = useRef<string | null>(null)
  // 加载/导入配置后待执行的「自动 fit view」：等节点测量完 + 实例就绪再触发(见下方 effect)
  const pendingFitRef  = useRef(false)
  // 浏览器本地 JSON 文件选择器；隐藏 input 由工具栏按钮触发。
  const localConfigInputRef = useRef<HTMLInputElement | null>(null)
  const editorMainRef = useRef<HTMLDivElement | null>(null)
  const editorPageRef = useRef<HTMLDivElement | null>(null)
  const panelResizeRef = useRef<{
    axis: 'right' | 'bottom'
    pointerId: number
    startPointer: number
    startSize: number
    latestSize: number
    previousCursor: string
    previousUserSelect: string
  } | null>(null)

  // Keep refs to the latest nodes/edges (used by paste / connect-validation / save)
  const nodesRef       = useRef<Node[]>([])
  const edgesRef       = useRef<Edge[]>([])
  // 复制/剪切的剪贴板（节点 + 内部连线 + ROI 区域）
  const clipboardRef   = useRef<{
    nodes: Node[]
    edges: Edge[]
    roi: Record<string, { zones: Zone[]; res?: [number, number] }>
  } | null>(null)
  useEffect(() => { nodesRef.current = nodes }, [nodes])
  useEffect(() => { edgesRef.current = edges }, [edges])

  // ── 未保存改动追踪 ──
  // savedSigRef: 上次「保存/加载」时的画布基线签名；当前签名与它不同 = 有未保存改动。
  // 初值 = 空画布签名 → 加载完成前(含异步拉取配置期间)空画布不会被误判为「有改动」。
  const savedSigRef        = useRef<string>(
    histSig({ nodes: [], edges: [], roi: {}, gs: DEFAULT_GLOBAL_SETTINGS })
  )
  const dirtyRef           = useRef(false)
  const toastTimer         = useRef<ReturnType<typeof setTimeout> | null>(null)

  const [saving,         setSaving]        = useState(false)
  const [toast,          setToast]         = useState<{ msg: string; ok: boolean } | null>(null)
  const [globalSettings, setGlobalSettings] = useState<GlobalSettingsData>(DEFAULT_GLOBAL_SETTINGS)
  const [importFiles,    setImportFiles]   = useState<string[]>([])
  const [showImport,     setShowImport]    = useState(false)
  const [leavePrompt, setLeavePrompt] = useState<{
    action: '离开' | '切换'; destination: string; proceed: () => void | Promise<void>
  } | null>(null)
  const [switching, setSwitching] = useState(false)
  const [mobilePanel, setMobilePanel] = useState<'global' | 'json' | null>(null)
  const guardDraft = (action: '离开' | '切换', destination: string, proceed: () => void | Promise<void>) => {
    if (dirtyRef.current) { setToast(null); setLeavePrompt({ action, destination, proceed }) }
    else void proceed()
  }
  const [showIntegrations, setShowIntegrations] = useState(false)
  const [rightPanelWidth, setRightPanelWidth] = useState(() =>
    storedPanelSize(RIGHT_PANEL_STORAGE_KEY, RIGHT_PANEL_DEFAULT, RIGHT_PANEL_MIN, RIGHT_PANEL_MAX))
  const [bottomPanelAuto, setBottomPanelAuto] = useState(() => {
    try { return window.localStorage.getItem(BOTTOM_PANEL_MODE_KEY) !== 'manual' }
    catch { return true }
  })
  const bottomContentHeight = useRef(BOTTOM_PANEL_DEFAULT)
  const [bottomPanelHeight, setBottomPanelHeight] = useState(() =>
    storedPanelSize(BOTTOM_PANEL_STORAGE_KEY, BOTTOM_PANEL_DEFAULT, BOTTOM_PANEL_MIN, BOTTOM_PANEL_MAX))
  const fitBottomContent = useCallback((height: number) => {
    bottomContentHeight.current = height
    if (!bottomPanelAuto || panelResizeRef.current?.axis === 'bottom') return
    const available = (editorPageRef.current?.clientHeight ?? window.innerHeight) - 220
    setBottomPanelHeight(Math.min(Math.max(BOTTOM_PANEL_MIN, available), BOTTOM_PANEL_MAX,
      Math.max(BOTTOM_PANEL_MIN, height)))
  }, [bottomPanelAuto])
  const setBottomMode = useCallback((automatic: boolean) => {
    setBottomPanelAuto(automatic)
    try { window.localStorage.setItem(BOTTOM_PANEL_MODE_KEY, automatic ? 'auto' : 'manual') } catch { /* storage unavailable */ }
  }, [])
  // 当前正在编辑/将保存到的配置文件（相对 app 目录）。导入/另存为后会切到对应文件，
  // 之后「保存」写到这里 —— 这样可以在副本上改而不动 config.json。
  const [currentFile,    setCurrentFile]   = useState('assets/config.json')
  const remoteConfig = useRef<{ signature: string; value: Record<string, unknown> } | null>(null)
  const [configReady, setConfigReady] = useState(false)
  const [configConflict, setConfigConflict] = useState(false)
  const [logicCatalog, setLogicCatalog] = useState<{
    status: 'idle' | 'loading' | 'ready' | 'error'
    channel: string[]
    global: string[]
  }>({ status: 'idle', channel: [], global: [] })

  const roiZones    = useROIStore(s => s.zones)
  const setAllROI   = useROIStore(s => s.setAll)
  const loadConsole = useConsoleStore(s => s.load)

  useEffect(() => {
    const fitPanelSizes = () => {
      const rightMax = Math.min(RIGHT_PANEL_MAX, Math.max(RIGHT_PANEL_MIN,
        (editorMainRef.current?.clientWidth ?? window.innerWidth) - 320))
      const bottomMax = Math.min(BOTTOM_PANEL_MAX, Math.max(BOTTOM_PANEL_MIN,
        (editorPageRef.current?.clientHeight ?? window.innerHeight) - 220))
      setRightPanelWidth(value => Math.min(value, rightMax))
      setBottomPanelHeight(value => Math.min(bottomPanelAuto ? bottomContentHeight.current : value, bottomMax))
    }
    fitPanelSizes()
    window.addEventListener('resize', fitPanelSizes)
    return () => {
      window.removeEventListener('resize', fitPanelSizes)
    }
  }, [bottomPanelAuto])

  useEffect(() => () => {
    const drag = panelResizeRef.current
    if (drag) {
      document.body.style.cursor = drag.previousCursor
      document.body.style.userSelect = drag.previousUserSelect
      panelResizeRef.current = null
    }
  }, [])

  const beginPanelResize = useCallback((
    axis: 'right' | 'bottom',
    event: React.PointerEvent<HTMLDivElement>,
  ) => {
    event.preventDefault()
    event.currentTarget.setPointerCapture(event.pointerId)
    const isRight = axis === 'right'
    if (!isRight) setBottomMode(false)
    panelResizeRef.current = {
      axis,
      pointerId: event.pointerId,
      startPointer: isRight ? event.clientX : event.clientY,
      startSize: isRight ? rightPanelWidth : bottomPanelHeight,
      latestSize: isRight ? rightPanelWidth : bottomPanelHeight,
      previousCursor: document.body.style.cursor,
      previousUserSelect: document.body.style.userSelect,
    }
    document.body.style.cursor = isRight ? 'col-resize' : 'row-resize'
    document.body.style.userSelect = 'none'
  }, [rightPanelWidth, bottomPanelHeight, setBottomMode])

  const movePanelResize = useCallback((event: React.PointerEvent<HTMLDivElement>) => {
    const drag = panelResizeRef.current
    if (!drag || drag.pointerId !== event.pointerId) return
    const isRight = drag.axis === 'right'
    const pointer = isRight ? event.clientX : event.clientY
    const requested = drag.startSize + drag.startPointer - pointer
    const available = isRight
      ? (editorMainRef.current?.clientWidth ?? window.innerWidth) - 320
      : (editorPageRef.current?.clientHeight ?? window.innerHeight) - 220
    const min = isRight ? RIGHT_PANEL_MIN : BOTTOM_PANEL_MIN
    const hardMax = isRight ? RIGHT_PANEL_MAX : BOTTOM_PANEL_MAX
    const next = Math.min(Math.max(min, available), hardMax, Math.max(min, requested))
    drag.latestSize = next
    if (isRight) setRightPanelWidth(next)
    else setBottomPanelHeight(next)
  }, [])

  const endPanelResize = useCallback((event: React.PointerEvent<HTMLDivElement>) => {
    const drag = panelResizeRef.current
    if (!drag || drag.pointerId !== event.pointerId) return
    savePanelSize(
      drag.axis === 'right' ? RIGHT_PANEL_STORAGE_KEY : BOTTOM_PANEL_STORAGE_KEY,
      drag.latestSize,
    )
    document.body.style.cursor = drag.previousCursor
    document.body.style.userSelect = drag.previousUserSelect
    panelResizeRef.current = null
    if (event.currentTarget.hasPointerCapture(event.pointerId)) {
      event.currentTarget.releasePointerCapture(event.pointerId)
    }
  }, [])

  const resizePanelByKeyboard = useCallback((
    axis: 'right' | 'bottom',
    event: React.KeyboardEvent<HTMLDivElement>,
  ) => {
    const relevant = axis === 'right'
      ? event.key === 'ArrowLeft' || event.key === 'ArrowRight'
      : event.key === 'ArrowUp' || event.key === 'ArrowDown'
    if (!relevant) return
    event.preventDefault()
    const grow = event.key === 'ArrowLeft' || event.key === 'ArrowUp'
    const step = event.shiftKey ? 50 : 10
    if (axis === 'right') {
      const available = (editorMainRef.current?.clientWidth ?? window.innerWidth) - 320
      const max = Math.min(RIGHT_PANEL_MAX, Math.max(RIGHT_PANEL_MIN, available))
      const next = Math.min(max, Math.max(RIGHT_PANEL_MIN,
        rightPanelWidth + (grow ? step : -step)))
      setRightPanelWidth(next)
      savePanelSize(RIGHT_PANEL_STORAGE_KEY, next)
    } else {
      setBottomMode(false)
      const available = (editorPageRef.current?.clientHeight ?? window.innerHeight) - 220
      const max = Math.min(BOTTOM_PANEL_MAX, Math.max(BOTTOM_PANEL_MIN, available))
      const next = Math.min(max, Math.max(BOTTOM_PANEL_MIN,
        bottomPanelHeight + (grow ? step : -step)))
      setBottomPanelHeight(next)
      savePanelSize(BOTTOM_PANEL_STORAGE_KEY, next)
    }
  }, [rightPanelWidth, bottomPanelHeight, setBottomMode])

  // ── 撤销/恢复 历史栈 (Ctrl+Z / Ctrl+Y) ──
  const gsRef   = useRef(globalSettings)
  useEffect(() => { gsRef.current = globalSettings }, [globalSettings])
  const histRef = useRef<{ stack: HistorySnap[]; idx: number; restoring: boolean }>(
    { stack: [], idx: -1, restoring: false }
  )

  // ── Currently selected node → drives the config sidebar ──
  const selectedNode = useMemo(
    () => nodes.find(n => n.selected) ?? null,
    [nodes]
  )
  const channelIds = useMemo(() => nodes
    .filter(node => node.type === 'stream')
    .map(node => Number((node.data as Record<string, unknown>).channel_id ?? 0))
    .filter(Number.isFinite)
    .sort((a, b) => a - b), [nodes])
  const selectedGlobalInputs = useMemo(() => {
    if (selectedNode?.type !== 'globalLogic') return []
    const inputs = edges
      .filter(edge => edge.target === selectedNode.id && edge.targetHandle === 'global-in')
      .map(edge => nodes.find(node => node.id === edge.source))
      .filter((node): node is Node => node?.type === 'logic' || node?.type === 'stream')
      .map(logicNode => channelInputForLogic(logicNode, nodes, edges))
      .filter((input): input is { channelId: number; logic: string } => input != null)
    return inputs.sort((a, b) => a.channelId - b.channelId)
  }, [selectedNode, nodes, edges])
  const selectedModelIdError = useMemo(() => {
    if (selectedNode?.type !== 'model') return null
    const modelId = String((selectedNode.data as Record<string, unknown>).id ?? '').trim()
    if (!modelId) return null // 空值/格式错误由输入框自身提示。
    const streamEdge = edges.find(edge => edge.target === selectedNode.id && edge.targetHandle === 'stream-in')
    if (!streamEdge) return null
    const duplicate = edges
      .filter(edge => edge.source === streamEdge.source && edge.sourceHandle === 'stream-out'
        && edge.target !== selectedNode.id)
      .map(edge => nodes.find(node => node.id === edge.target))
      .some(node => node?.type === 'model'
        && String((node.data as Record<string, unknown>).id ?? '').trim() === modelId)
    return duplicate ? `同一通道内的模型业务 ID“${modelId}”重复` : null
  }, [selectedNode, nodes, edges])
  const selectedReportChannelIds = useMemo(() => {
    if (selectedNode?.type !== 'report') return channelIds
    const incoming = edges.find(edge =>
      edge.target === selectedNode.id && edge.targetHandle === 'report-in')
    const source = incoming ? nodes.find(node => node.id === incoming.source) : null
    if (source?.type !== 'globalLogic') return channelIds
    return [...new Set(edges
      .filter(edge => edge.target === source.id && edge.targetHandle === 'global-in')
      .map(edge => nodes.find(node => node.id === edge.source))
      .filter((node): node is Node => node?.type === 'logic' || node?.type === 'stream')
      .map(logicNode => channelInputForLogic(logicNode, nodes, edges)?.channelId)
      .filter((channelId): channelId is number => channelId != null))]
      .sort((a, b) => a - b)
  }, [selectedNode, channelIds, nodes, edges])

  // 与“保存”共用同一个序列化函数：完整预览和节点片段都从这一个结果读取。
  const previewConfig = useMemo(() => {
    const result = graphToConfig(nodes, edges, roiZones, globalSettings)
    return result?.config ?? null
  }, [nodes, edges, roiZones, globalSettings])
  const previewJson = useMemo(() =>
    previewConfig ? JSON.stringify(previewConfig, null, 2) : null,
  [previewConfig])
  const selectedReportConfig = useMemo(() => {
    if (selectedNode?.type !== 'report' || !previewConfig) return null
    return reportConfigPreviewForNode(selectedNode, nodes, edges, previewConfig)
  }, [selectedNode, nodes, edges, previewConfig])

  // ── Update node data from config panel (outside ReactFlow context) ──
  const handleUpdateNodeData = useCallback((nodeId: string, patch: Record<string, unknown>) => {
    setNodes(prev => updateNodeConfiguration(prev, edgesRef.current, nodeId, patch))
  }, [setNodes])

  // Sync appName to editorStore, load assets
  useEffect(() => {
    let cancelled = false
    if (appName) {
      setAppName(appName)
      loadAssets(appName)
      loadDeliveryConnections(appName)
      setLogicCatalog({ status: 'loading', channel: [], global: [] })
      fetchAppLogics(appName)
        .then(result => {
          if (cancelled) return
          setLogicCatalog(result.error
            ? { status: 'error', channel: [], global: [] }
            : {
                status: 'ready',
                channel: result.channel_logics.map(item => item.name),
                global: result.global_logics.map(item => item.name),
              })
        })
        .catch(() => {
          if (!cancelled) setLogicCatalog({ status: 'error', channel: [], global: [] })
        })
    }
    return () => { cancelled = true }
  }, [appName, setAppName, loadAssets, loadDeliveryConnections])

  // 全局最大FPS → editorStore：ROINode 抓 USB 帧时按它推算采集分辨率(与 C++ 一致)，避免 ROI 错位
  useEffect(() => {
    setGlobalMaxFps(Number(globalSettings.max_fps ?? 25))
  }, [globalSettings.max_fps, setGlobalMaxFps])

  useEffect(() => { loadConsole() }, [loadConsole])

  // 有未保存改动时，拦截「关闭标签页 / 刷新 / 浏览器后退」——弹原生确认，防止误触丢失配置
  useEffect(() => {
    if (!dirty) return
    const onBeforeUnload = (e: BeforeUnloadEvent) => { e.preventDefault(); e.returnValue = '' }
    window.addEventListener('beforeunload', onBeforeUnload)
    return () => window.removeEventListener('beforeunload', onBeforeUnload)
  }, [dirty])

  // 离开编辑器（卸载）时清掉全局 dirty 标志，避免在别的页面残留导航拦截
  useEffect(() => () => { setDirty(false) }, [setDirty])

  useEffect(() => {
    if (!appName) return
    let active = true
    setConfigReady(false); setConfigConflict(false); remoteConfig.current = null
    // Reading must not create or replace a missing/unreadable configuration.
    const base = (configParam || 'config.json').replace(/\\/g, '/').split('/').pop() || 'config.json'
    const targetRel = `assets/${base}`
    const isDefault = targetRel === 'assets/config.json'
    setCurrentFile(targetRel)
    ;(async () => {
      try {
        let cfg: Record<string, unknown> | null = null
        if (isDefault) {
          cfg = await fetchConfig(appName) as Record<string, unknown> | null
        } else {
          cfg = await loadConfigFile(appName, targetRel)
        }

        if (!active) return
        if (cfg == null) {
          applyConfig({})
          remoteConfig.current = { signature: configSignature(null), value: {} }
          return
        }

        applyConfig(cfg)
      } catch { if (active) setConfigReady(true) }
    })()
    return () => { active = false }
  }, [appName, configParam]) // eslint-disable-line

  // applyConfig: load nodes/edges, then fit view.
  // 画布坐标随配置一起存(config._editor_layout, 见 graphToConfig/configToGraph)，由
  // configToGraph 按「通道序号 + 角色」还原 —— 每份配置自带各自的布局，互不影响，无需 localStorage。
  const applyConfig = (
    cfg: Record<string, unknown>,
    markAsSaved = true,
  ) => {
    const { nodes: n, edges: e, roiMapping, globalSettings: gs } =
      configToGraph(cfg)

    setNodes(n)
    setEdges(e)
    setAllROI(roiMapping)
    setGlobalSettings(gs)
    // 加载/导入新配置 → 重置撤销历史（每份配置各自独立的历史）
    histRef.current = { stack: [], idx: -1, restoring: false }
    // 干净基线：直接用刚生成的图算签名，而不是等多次 setState 落定后再从实时状态采样。
    // 节点走 React state、ROI 走 Zustand store，二者可能分属不同 commit；若在中途采样基线，
    // 余下状态到位时就会被误判成「有改动」——这正是"什么都没动却提示未保存"的根因。
    if (markAsSaved) {
      remoteConfig.current = { signature: configSignature(cfg), value: cfg }
      setConfigReady(true); setConfigConflict(false)
      savedSigRef.current = histSig({ nodes: n, edges: e, roi: roiMapping, gs })
      if (dirtyRef.current) { dirtyRef.current = false; setDirty(false) }
    } else {
      // 本地文件只进入浏览器内存，尚未写入板端；使用不可能等于画布 JSON 的基线强制标记未保存。
      savedSigRef.current = '__LOCAL_CONFIG_NOT_SAVED__'
      dirtyRef.current = true
      setDirty(true)
    }
    // 标记「这次加载完要自动 fit view」；具体何时触发交给下方 effect(等节点测量 + 实例就绪)
    pendingFitRef.current = true
  }

  const configSyncError = useAutoSync(async () => {
    if (!appName) throw new Error('未选择程序')
    const cfg = await readBoardConfig(appName, currentFile)
    if (!cfg && remoteConfig.current?.signature !== configSignature(null)) throw new Error('当前配置文件已不存在，请重新选择文件或另存为')
    return cfg as Record<string, unknown> | null
  }, cfg => {
    if (!cfg) return
    const signature = configSignature(cfg)
    if (signature === remoteConfig.current?.signature) { setConfigConflict(false); return }
    if (dirtyRef.current) {
      remoteConfig.current = { signature: remoteConfig.current?.signature ?? configSignature(null), value: cfg }
      setConfigConflict(true)
    } else applyConfig(cfg)
  }, { enabled: !!appName && configReady && !saving && !switching, scope: `${appName}/${currentFile}`, immediate: false })
  const resourceSyncError = useAutoSync(() => Promise.all([fetchAssets(appName!), fetchConnections(appName!), fetchConfigFiles(appName!), fetchAppLogics(appName!)]),
    ([nextAssets, connections, files, logics]) => {
      if (useEditorStore.getState().appName !== appName) return
      useEditorStore.setState(state => ({
        assets: configSignature(state.assets) === configSignature(nextAssets) ? state.assets : nextAssets,
        assetsForApp: appName!, assetsStatus: 'ready', deliveryConnections: connections.connections ?? {},
      }))
      setImportFiles(current => configSignature(current) === configSignature(files) ? current : files)
      setLogicCatalog({ status: logics.error ? 'error' : 'ready', channel: logics.channel_logics.map(item => item.name), global: logics.global_logics.map(item => item.name) })
    }, { enabled: !!appName && configReady && !saving && !showIntegrations, scope: appName, immediate: false, intervalMs: 5000 })

  // 自动 fit view：加载/导入配置后(pendingFitRef=true)，等节点进入状态且实例就绪再触发。
  // 用双 rAF 留一帧给 React Flow 测量节点尺寸，比固定 setTimeout(50) 可靠——每次打开/换配置都生效。
  // 节点是确定性进入状态的：实例后于节点就绪时此 effect 也会因 rfInstance 变化重跑，不会漏。
  useEffect(() => {
    if (!pendingFitRef.current || !rfInstance || nodes.length === 0) return
    let raf2 = 0
    const raf1 = requestAnimationFrame(() => {
      raf2 = requestAnimationFrame(() => {
        rfInstance.fitView({ padding: 0.12, duration: 300 })
        pendingFitRef.current = false
      })
    })
    return () => { cancelAnimationFrame(raf1); cancelAnimationFrame(raf2) }
  }, [nodes, rfInstance])

  const dismissToast = () => {
    if (toastTimer.current) { clearTimeout(toastTimer.current); toastTimer.current = null }
    setToast(null)
  }

  const showToast = useCallback((msg: string, ok = true) => {
    if (toastTimer.current) { clearTimeout(toastTimer.current); toastTimer.current = null }
    setToast({ msg, ok })
    // 成功提示 3s 自动消失；失败提示常驻，直到用户点 ✕ 关闭，避免错过「保存失败」等原因
    if (ok) toastTimer.current = setTimeout(() => { setToast(null); toastTimer.current = null }, 3000)
  }, [])

  // 把当前画布标记为「已保存」（保存 / 另存成功后调用；此时画布未变，refs 即当前值）
  const markClean = (writtenSignature: string) => {
    savedSigRef.current = writtenSignature
    const stillDirty = histSig(makeHistorySnap()) !== writtenSignature
    dirtyRef.current = stillDirty; setDirty(stillDirty)
  }

  // ── Colored edges based on source handle ──
  const onConnect = useCallback((params: Connection) => {
    if (params.sourceHandle === 'global-out' || params.targetHandle === 'global-in') {
      const sourceNode = nodesRef.current.find(node => node.id === params.source)
      const targetNode = nodesRef.current.find(node => node.id === params.target)
      if (!['logic', 'stream'].includes(sourceNode?.type ?? '') || targetNode?.type !== 'globalLogic') {
        showToast('全局逻辑的输入只能来自视频流或单通道逻辑节点', false)
        return
      }
      const duplicated = edgesRef.current.some(edge =>
        edge.source === params.source && edge.target === params.target
        && edge.sourceHandle === 'global-out' && edge.targetHandle === 'global-in')
      if (duplicated) {
        showToast('这一路通道已经连接到该全局逻辑', false)
        return
      }
    }
    if (params.targetHandle === 'logic-in') {
      const source = nodesRef.current.find(node => node.id === params.source)
      const target = nodesRef.current.find(node => node.id === params.target)
      if (!['stream', 'model'].includes(String(source?.type ?? '')) || target?.type !== 'logic') {
        showToast('单通道逻辑只能接收视频流或该视频流的模型结果', false)
        return
      }
      const sourceStreamId = source?.type === 'stream'
        ? source.id
        : edgesRef.current.find(edge =>
            edge.target === source?.id && edge.targetHandle === 'stream-in')?.source
      if (!sourceStreamId) {
        showToast('请先把模型节点连接到视频流，再连接单通道逻辑', false)
        return
      }
      const existingStreamIds = edgesRef.current
        .filter(edge => edge.target === params.target && edge.targetHandle === 'logic-in')
        .map(edge => {
          const input = nodesRef.current.find(node => node.id === edge.source)
          return input?.type === 'stream'
            ? input.id
            : edgesRef.current.find(candidate =>
                candidate.target === input?.id && candidate.targetHandle === 'stream-in')?.source
        })
        .filter((streamId): streamId is string => !!streamId)
      if (sourceStreamId && existingStreamIds.some(streamId => streamId !== sourceStreamId)) {
        showToast('一个单通道逻辑节点不能合并不同视频通道；跨通道聚合请使用全局逻辑节点', false)
        return
      }
    }
    // ROI 与算法链路解耦：一个 ROI 节点只归属一个视频流，一个视频流也只接一个 ROI 节点。
    if (params.sourceHandle === 'roi-out' || params.targetHandle === 'roi-in') {
      const sourceNode = nodesRef.current.find(node => node.id === params.source)
      const targetNode = nodesRef.current.find(node => node.id === params.target)
      if (sourceNode?.type !== 'roi' || targetNode?.type !== 'stream') {
        showToast('ROI 区域只能连接到视频流节点', false)
        return
      }
      const roiAlreadyUsed = edgesRef.current.some(
        e => e.source === params.source && e.sourceHandle === 'roi-out'
      )
      if (roiAlreadyUsed) {
        showToast('一个 ROI 节点只能归属于一个视频流', false)
        return
      }
      const streamAlreadyHasRoi = edgesRef.current.some(
        e => e.target === params.target && e.targetHandle === 'roi-in'
      )
      if (streamAlreadyHasRoi) {
        showToast('一个视频流只能连接一个 ROI 节点；一个节点内可以配置多个区域', false)
        return
      }
    }
    // 一个视频流可连接多个模型；但“多模型推理”和“直连逻辑的无推理模式”不能混用。
    if (params.sourceHandle === 'stream-out') {
      const targetNode = nodesRef.current.find(node => node.id === params.target)
      const existingTargets = edgesRef.current
        .filter(e => e.source === params.source && e.sourceHandle === 'stream-out')
        .map(e => nodesRef.current.find(node => node.id === e.target))
        .filter((node): node is Node => node != null)
      const canAddModel = targetNode?.type === 'model' &&
        existingTargets.every(node => node.type === 'model')
      if (existingTargets.length > 0 && !canAddModel) {
        showToast('视频流可以连接多个模型，但不能同时直连逻辑函数和模型', false)
        return
      }
      const targetAlreadyUsed = edgesRef.current.some(
        e => e.target === params.target && e.targetHandle === 'stream-in'
      )
      if (targetNode?.type === 'model' && targetAlreadyUsed) {
        showToast('该模型节点已经连接了一个视频流', false)
        return
      }
    }
    // 每个模型只能汇入一个逻辑节点，避免保存时产生有歧义的模型结果去向。
    if (params.sourceHandle === 'logic-out') {
      const alreadyConnected = edgesRef.current.some(
        e => e.source === params.source && e.sourceHandle === 'logic-out'
      )
      if (alreadyConnected) {
        showToast('一个模型节点只能连接一个逻辑节点', false)
        return
      }
    }
    // 一个上报节点只属于一路通道；同一逻辑可从 report-out 连接多个独立上报节点。
    if (params.targetHandle === 'report-in') {
      const alreadyConnected = edgesRef.current.some(
        e => e.target === params.target && e.targetHandle === 'report-in'
      )
      if (alreadyConnected) {
        showToast('一个上报配置节点只能连接一路通道；请新增另一个上报节点', false)
        return
      }
      const source = nodesRef.current.find(node => node.id === params.source)
      const logicName = String((source?.data as Record<string, unknown> | undefined)?.logic ?? '')
      const siblingId = edgesRef.current.find(edge => edge.source === params.source
        && edge.targetHandle === 'report-in')?.target
      const sibling = nodesRef.current.find(node => node.id === siblingId)
      const shared = sibling ? sharedReportSettings(sibling.data) : null
      {
        setNodes(nodes => nodes.map(node => node.id === params.target
          ? { ...node, data: {
              ...(node.data as Record<string, unknown>),
              ...(shared ? { ...shared, report_policy: {
                ...(node.data.report_policy as Record<string, unknown>),
                ...(shared.report_policy as Record<string, unknown>),
              } } : {}),
              logic_name: logicName,
              logic_kind: source?.type === 'globalLogic' ? 'global' : 'channel',
            } }
          : node))
      }
    }
    const color = EDGE_COLORS[params.sourceHandle ?? ''] ?? '#4f8ef7'
    setEdges(eds => addEdge({
      ...params,
      type: 'default',
      style: { stroke: color, strokeWidth: 1.5 },
      markerEnd: { type: MarkerType.ArrowClosed, color },
    }, eds))
  }, [setEdges])

  // ── Drag-from-palette ──
  const onDragOver = useCallback((event: React.DragEvent) => {
    event.preventDefault()
    event.dataTransfer.dropEffect = 'copy'
  }, [])

  const addPaletteNode = useCallback((nodeType: string, point: { x: number; y: number }) => {
    if (!nodeType || !rfInstance) return
    // 白名单防御：只接受主画布 palette 注册过的类型。
    if (!(nodeType in NODE_DEFAULTS)) return
    const position = rfInstance.screenToFlowPosition(point)
    const id = uid(nodeType)
    setNodes(ns => {
      const data = { ...(NODE_DEFAULTS[nodeType] ?? {}) }
      // 新增 YOLO 节点默认交给 RKNN runtime 自动调度；仍可在节点面板手工固定核心。
      if (nodeType === 'model') {
        data.id = nextModelBusinessId(ns)
        data.npu_core = -1
      }
      // 一个上报节点固定一条投递，并使用节点级唯一 ID。
      if (nodeType === 'report') {
        data.report_policy = {
          ...((data.report_policy as Record<string, unknown>) ?? {}),
          deliveries: [{
            id: `delivery_${id}`,
            enabled: true,
            connection_id: '',
            contract_id: '', contract_revision: '',
            media: [],
          }],
        }
      }
      if (nodeType === 'globalLogic')
        data.instance_id = `global_${id}`
      return [...ns, { id, type: nodeType, position, data } as Node]
    })
  }, [rfInstance, setNodes])

  const onDrop = (event: React.DragEvent) => {
    event.preventDefault()
    event.stopPropagation()
    const nodeType = event.dataTransfer.getData('application/reactflow')
      || event.dataTransfer.getData('text/plain')
      || dragNodeTypeRef.current
      || ''
    dragNodeTypeRef.current = null
    addPaletteNode(nodeType, { x: event.clientX, y: event.clientY })
  }

  // ── 复制 / 剪切 / 粘贴 选中节点 (Ctrl+C / X / V) ──
  const copySelection = useCallback((): number => {
    const sel = nodesRef.current.filter(n => n.selected)
    if (sel.length === 0) return 0
    const selIds = new Set(sel.map(n => n.id))
    // 只带上两端都在选区里的连线
    const innerEdges = edgesRef.current.filter(e => selIds.has(e.source) && selIds.has(e.target))
    const { zones, resolutions } = useROIStore.getState()
    const roi: Record<string, { zones: Zone[]; res?: [number, number] }> = {}
    sel.forEach(n => {
      if (n.type === 'roi' && zones[n.id]?.length) roi[n.id] = { zones: zones[n.id], res: resolutions[n.id] }
    })
    clipboardRef.current = {
      nodes: sel.map(n => ({ ...n, data: { ...(n.data as Record<string, unknown>) } })),
      edges: innerEdges.map(e => ({ ...e })),
      roi,
    }
    return sel.length
  }, [])

  const deleteSelection = useCallback((): number => {
    const selIds = new Set(nodesRef.current.filter(n => n.selected).map(n => n.id))
    if (selIds.size === 0) return 0
    const { clearZones } = useROIStore.getState()
    nodesRef.current.forEach(n => { if (selIds.has(n.id) && n.type === 'roi') clearZones(n.id) })
    setNodes(ns => ns.filter(n => !selIds.has(n.id)))
    setEdges(es => es.filter(e => !selIds.has(e.source) && !selIds.has(e.target)))
    return selIds.size
  }, [setNodes, setEdges])

  const pasteClipboard = useCallback((): number => {
    const clip = clipboardRef.current
    if (!clip || clip.nodes.length === 0) return 0
    const OFFSET = 40
    const idMap = new Map<string, string>()

    // 给粘贴出来的视频流节点分配未占用的通道号, 避免通道号撞车
    const usedCh = new Set<number>(
      nodesRef.current.filter(n => n.type === 'stream')
        .map(n => Number((n.data as Record<string, unknown>).channel_id ?? 0))
    )
    let probe = 0
    const nextFreeCh = () => { while (usedCh.has(probe)) probe++; usedCh.add(probe); return probe }

    const newNodes: Node[] = clip.nodes.map(n => {
      const newId = uid(n.type ?? 'node')
      idMap.set(n.id, newId)
      const data = { ...(n.data as Record<string, unknown>) }
      if (n.type === 'stream') data.channel_id = nextFreeCh()
      // 粘贴出的模型保留原绑核选择；缺省时使用 RKNN runtime 自动调度。
      if (n.type === 'model' && data.npu_core == null) data.npu_core = -1
      if (n.type === 'globalLogic') data.instance_id = `global_${newId}`
      return { ...n, id: newId, selected: true,
               position: { x: n.position.x + OFFSET, y: n.position.y + OFFSET }, data } as Node
    })
    const newEdges: Edge[] = clip.edges.map(e => ({
      ...e, id: uid('e'),
      source: idMap.get(e.source) as string,
      target: idMap.get(e.target) as string,
    }))

    // ROI 区域复制到新节点 ID
    const { setZones } = useROIStore.getState()
    Object.entries(clip.roi).forEach(([oldId, v]) => {
      const newId = idMap.get(oldId)
      if (newId) setZones(newId, v.zones, v.res?.[0], v.res?.[1])
    })

    setNodes(ns => ns.map((n): Node => ({ ...n, selected: false })).concat(newNodes))
    setEdges(es => es.concat(newEdges))

    // 连续粘贴逐次错开, 不重叠
    clipboardRef.current = {
      ...clip,
      nodes: clip.nodes.map(n => ({ ...n, position: { x: n.position.x + OFFSET, y: n.position.y + OFFSET } })),
    }
    return newNodes.length
  }, [setNodes, setEdges])

  // ── 撤销 / 恢复 ──
  const makeHistorySnap = useCallback((): HistorySnap => ({
    nodes: nodesRef.current.map(n => ({ ...n, data: { ...(n.data as Record<string, unknown>) } })),
    edges: edgesRef.current.map(e => ({ ...e })),
    roi: JSON.parse(JSON.stringify(useROIStore.getState().zones)),
    gs: { ...gsRef.current },
  }), [])

  const restoreHistory = useCallback((s: HistorySnap) => {
    histRef.current.restoring = true
    setNodes(s.nodes.map(n => ({ ...n, data: { ...(n.data as Record<string, unknown>) } })))
    setEdges(s.edges.map(e => ({ ...e })))
    useROIStore.getState().setAll(JSON.parse(JSON.stringify(s.roi)))
    setGlobalSettings({ ...s.gs })
  }, [setNodes, setEdges])

  const undo = useCallback((): boolean => {
    const h = histRef.current
    if (h.idx <= 0) return false
    h.idx -= 1
    restoreHistory(h.stack[h.idx])
    return true
  }, [restoreHistory])

  const redo = useCallback((): boolean => {
    const h = histRef.current
    if (h.idx >= h.stack.length - 1) return false
    h.idx += 1
    restoreHistory(h.stack[h.idx])
    return true
  }, [restoreHistory])

  // 防抖记录历史：状态稳定 400ms 后入栈（自然合并连续拖拽/输入）；跳过 restore 自身引发的变更
  useEffect(() => {
    const h = histRef.current
    // ── 未保存改动判定：当前画布签名与「上次保存/加载」的基线比对（含撤销/恢复后）──
    // 基线在 applyConfig / markClean 里同步设定，这里只做纯比较，不再从实时状态采样基线。
    const curSig = histSig(makeHistorySnap())
    const nd = curSig !== savedSigRef.current
    if (nd !== dirtyRef.current) { dirtyRef.current = nd; setDirty(nd) }
    if (h.restoring) { h.restoring = false; return }
    const timer = setTimeout(() => {
      const snap = makeHistorySnap()
      if (h.idx >= 0 && histSig(h.stack[h.idx]) === histSig(snap)) return
      h.stack = h.stack.slice(0, h.idx + 1)
      h.stack.push(snap)
      if (h.stack.length > 60) h.stack.shift()
      h.idx = h.stack.length - 1
    }, 400)
    return () => clearTimeout(timer)
  }, [nodes, edges, roiZones, globalSettings, makeHistorySnap])

  // ── 数字输入框：禁用方向键增减 + 滚轮改值，只能键盘直接输入 ──
  useEffect(() => {
    const isNumInput = (el: EventTarget | null): el is HTMLInputElement =>
      el instanceof HTMLInputElement && el.type === 'number'
    const onKeyDown = (e: KeyboardEvent) => {
      if ((e.key === 'ArrowUp' || e.key === 'ArrowDown') && isNumInput(e.target)) e.preventDefault()
    }
    const onWheel = (e: WheelEvent) => {
      if (isNumInput(e.target) && e.target === document.activeElement) e.preventDefault()
    }
    document.addEventListener('keydown', onKeyDown, true)
    document.addEventListener('wheel', onWheel, { passive: false })
    return () => {
      document.removeEventListener('keydown', onKeyDown, true)
      document.removeEventListener('wheel', onWheel)
    }
  }, [])

  // ── Ctrl + C / X / V / Z / Y 快捷键 ──
  useEffect(() => {
    const flash = (msg: string) => {
      if (toastTimer.current) clearTimeout(toastTimer.current)
      setToast({ msg, ok: true })
      toastTimer.current = setTimeout(() => { setToast(null); toastTimer.current = null }, 1500)
    }
    const onKey = (e: KeyboardEvent) => {
      if (!(e.ctrlKey || e.metaKey) || e.altKey || document.querySelector('dialog[open]')) return
      // 在输入框/下拉里打字时不抢快捷键
      const t = e.target as HTMLElement | null
      if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA' ||
                t.tagName === 'SELECT' || t.isContentEditable)) return
      const k = e.key.toLowerCase()
      // 撤销 / 恢复（Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z）
      if (k === 'z' && !e.shiftKey) { if (undo()) { e.preventDefault(); flash('已撤销') } return }
      if (k === 'y' || (k === 'z' && e.shiftKey)) { if (redo()) { e.preventDefault(); flash('已恢复') } return }
      // 复制 / 剪切 / 粘贴（不带 Shift）
      if (e.shiftKey) return
      if (k === 'c') { const n = copySelection(); if (n) { e.preventDefault(); flash(`已复制 ${n} 个节点`) } }
      else if (k === 'x') { const n = copySelection(); if (n) { deleteSelection(); e.preventDefault(); flash(`已剪切 ${n} 个节点`) } }
      else if (k === 'v') { const n = pasteClipboard(); if (n) { e.preventDefault(); flash(`已粘贴 ${n} 个节点`) } }
    }
    window.addEventListener('keydown', onKey)
    return () => window.removeEventListener('keydown', onKey)
  }, [copySelection, deleteSelection, pasteClipboard, undo, redo])

  // ── Import ──
  const handleImportClick = async () => {
    if (!appName) return
    try {
      const files = await fetchConfigFiles(appName)
      setImportFiles(files); setShowImport(true)
    } catch { showToast('获取文件列表失败', false) }
  }

  const handleImportFile = async (filePath: string) => {
    if (!appName) return
    setShowImport(false)
    setSwitching(true)
    try {
      const cfg = await loadConfigFile(appName, filePath)
      // ROI 与画布布局都从当前配置文件恢复，每份配置互不串用。
      applyConfig(cfg)
      setCurrentFile(filePath)   // 之后「保存」写回这份文件，不动 config.json
      showToast(`已加载 ${filePath}（保存将写入此文件）`)
    } catch (e: unknown) {
      showToast(`加载失败: ${e instanceof Error ? e.message : String(e)}`, false)
    } finally { setSwitching(false) }
  }

  // ── 从操作电脑导入 JSON：只加载到画布，点击“保存/另存为”后才写入板端 ──
  const handleLocalConfigFile = async (event: React.ChangeEvent<HTMLInputElement>) => {
    const input = event.currentTarget
    const file = input.files?.[0]
    // 清空选择值，允许用户修正文件后再次选择同一个文件名。
    input.value = ''
    if (!file) return

    try {
      const parsed: unknown = JSON.parse(await file.text())
      if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed))
        throw new Error('JSON 根节点必须是对象')
      const cfg = parsed as Record<string, unknown>
      if (!Array.isArray(cfg.channels))
        throw new Error('缺少 channels 数组，不是有效的 RK3588 配置文件')
      if (!cfg.global || typeof cfg.global !== 'object' || Array.isArray(cfg.global))
        throw new Error('缺少 global 对象，不是有效的 RK3588 配置文件')

      let fileName = file.name.replace(/\\/g, '/').split('/').pop() || 'config_imported.json'
      if (!fileName.toLowerCase().endsWith('.json')) fileName += '.json'
      // ROI 只从 channels[].roi_zones 恢复。
      if (!appName) return
      const path = `assets/${fileName}`
      guardDraft('切换', fileName, async () => {
        setSwitching(true)
        try {
          const baseline = await readBoardConfig(appName, path)
          remoteConfig.current = { signature: configSignature(baseline), value: baseline ?? {} }
          setConfigConflict(false)
          applyConfig(cfg, false)
          setCurrentFile(path)
          setShowImport(false)
          showToast(`已从电脑导入 ${fileName}，尚未写入板端；请点击保存或另存为`)
        } catch (error) { showToast(`读取板端目标文件失败：${apiErrorMessage(error)}`, false) }
        finally { setSwitching(false) }
      })
    } catch (e: unknown) {
      showToast(`本地配置导入失败: ${e instanceof Error ? e.message : String(e)}`, false)
    }
  }

  // ── 新建：创建一个空配置文件并切到空白画布编辑它 ──
  const handleNewFile = async () => {
    if (!appName) { showToast('未选择程序', false); return }
    const input = window.prompt('新建配置文件名（保存到 assets/ 下，省略 .json 会自动补全）：', 'config_new.json')
    if (input == null) return
    let fname = input.trim().replace(/\\/g, '/').split('/').pop() ?? ''
    if (!fname) { showToast('文件名不能为空', false); return }
    if (!fname.toLowerCase().endsWith('.json')) fname += '.json'
    const path = `assets/${fname}`
    if (importFiles.includes(path) || path === 'assets/config.json') {
      if (!window.confirm(`${fname} 已存在，覆盖为一个空配置？`)) return
    }
    setShowImport(false)
    guardDraft('切换', fname, async () => {
      setSwitching(true)
      try {
        const r = await saveConfigFile(appName, path, {})
        applyConfig({})                    // 空白画布
        setCurrentFile(r.path)             // 之后「保存」写到新文件
        setShowImport(false)
        showToast(`已新建 ${fname}，现在编辑的是空配置`)
      } catch (e: unknown) {
        showToast(`新建失败: ${e instanceof Error ? e.message : String(e)}`, false)
      } finally { setSwitching(false) }
    })
  }

  // ── 删除一个配置文件 ──
  const handleDeleteFile = async (filePath: string) => {
    if (!appName) return
    const base = cfgBase(filePath)
    const isDefault = filePath === 'assets/config.json'
    const msg = isDefault
      ? `确定删除默认配置 ${base}？\n删除后该程序将没有默认配置，需重新新建或保存后才能以默认配置启动。`
      : `确定删除配置文件 ${base}？此操作不可恢复。`
    if (!window.confirm(msg)) return
    try {
      await deleteConfigFile(appName, filePath)
      let files: string[] = []
      try { files = await fetchConfigFiles(appName) } catch { /* 列表刷新失败不致命 */ }
      setImportFiles(files)
      if (files.length === 0) setShowImport(false)
      // 删的是当前正在编辑的文件 → 回到默认 config.json（保存会重新创建它）
      if (filePath === currentFile) {
        setCurrentFile('assets/config.json')
        showToast(`已删除 ${base}（当前编辑切回 config.json）`)
      } else {
        showToast(`已删除 ${base}`)
      }
    } catch (e: unknown) {
      showToast(`删除失败: ${e instanceof Error ? e.message : String(e)}`, false)
    }
  }

  // ── 由当前画布生成配置（含校验）；失败时弹 toast 并返回 null ──
  const buildConfig = (): { config: Record<string, unknown> } | null => {
    if (!appName) { showToast('未选择程序', false); return null }
    // 每个视频流节点本身就是合法通道；模型和后处理 logic 都是可选步骤。
    const streamNodes = nodes.filter(n => n.type === 'stream')
    if (streamNodes.length === 0) {
      showToast('画布为空：请至少添加一个视频流节点', false)
      return null
    }

    // 板端绝对路径直接交给文件播放通道。只有包内资源需要核对 assets/ 清单。
    const modelNodes = nodes.filter(n => n.type === 'model')
    const hasLocalAssetReference = streamNodes.some(({ data }) =>
      data.src_type === 'file' && !!data.url && !String(data.url).startsWith('/'))
      || modelNodes.some(node => {
        const data = node.data as Record<string, unknown>
        return data.enable !== false
          || !!String(data.model_path ?? '') || !!String(data.label_path ?? '')
      })
    if (hasLocalAssetReference
        && (assetsStatus !== 'ready' || assetsForApp !== appName)) {
      showToast(assetsStatus === 'loading'
        ? '正在核对模型、标签和视频文件，请稍后再保存'
        : '无法确认当前程序的资源文件，请刷新画布后再保存', false)
      return null
    }

    for (const streamNode of streamNodes) {
      const data = streamNode.data as Record<string, unknown>
      if (String(data.src_type ?? '') !== 'file') continue
      const channelId = Number(data.channel_id ?? 0)
      const path = String(data.url ?? '')
      if (!path) {
        showToast(`Ch.${channelId} 请填写板端视频路径或选择程序内的视频`, false)
        return null
      }
      if (!path.startsWith('/') && !assets.videos.includes(path)) {
        showToast(`Ch.${channelId} 的程序内视频不存在：${path}。板端其他目录请填写以 / 开头的绝对路径`, false)
        return null
      }
    }

    for (const modelNode of modelNodes) {
      const data = modelNode.data as Record<string, unknown>
      const modelId = String(data.id ?? '').trim() || '未命名模型'
      const enabled = data.enable !== false
      const modelPath = String(data.model_path ?? '')
      const labelPath = String(data.label_path ?? '')
      const modelType = String(data.model_type ?? 'yolov8_det').toLowerCase()
      if (enabled && !modelPath) {
        showToast(`模型 ${modelId} 尚未选择模型文件，不能保存`, false)
        return null
      }
      if (modelPath && !assets.models.includes(modelPath)) {
        showToast(`模型 ${modelId} 的模型文件不存在：${modelPath}。请重新选择或导入后再保存`, false)
        return null
      }
      if (enabled && requiresModelLabels(modelType) && !labelPath) {
        showToast(`模型 ${modelId} 尚未选择标签文件，不能保存`, false)
        return null
      }
      if (labelPath && !assets.labels.includes(labelPath)) {
        showToast(`模型 ${modelId} 的标签文件不存在：${labelPath}。请重新选择或导入后再保存`, false)
        return null
      }
    }

    // ── 检测所有视频流节点的重复通道号 ──
    const dupSet = new Set<number>()
    const dupNums: number[] = []
    streamNodes.forEach(n => {
        const cid = Number((n.data as Record<string, unknown>).channel_id ?? 0)
        if (dupSet.has(cid)) dupNums.push(cid)
        dupSet.add(cid)
      })
    if (dupNums.length > 0) {
      showToast(`通道号重复：Ch.${[...new Set(dupNums)].join('、')} — 请在视频流节点中修改后再保存`, false)
      return null
    }

    for (const streamNode of streamNodes) {
      const data = streamNode.data as Record<string, unknown>
      const raw = data.inference_roi
      if (raw && typeof raw === 'object' && !Array.isArray(raw)
          && !inferenceRoiConfig(raw)) {
        showToast(`Ch.${Number(data.channel_id ?? 0)} 的推理 ROI 无效，请重新绘制区域`, false)
        return null
      }
    }

    // 画了区域的 ROI 节点必须直接连接一路视频流，才能明确写入哪个通道的 roi_zones。
    for (const roiNode of nodes.filter(n => n.type === 'roi')) {
      const zones = roiZones[roiNode.id] ?? []
      if (zones.length === 0) continue

      const seenNames = new Set<string>()
      const duplicateNames = new Set<string>()
      zones.forEach(zone => {
        const name = zone.name.trim()
        if (!name) return
        if (seenNames.has(name)) duplicateNames.add(name)
        else seenNames.add(name)
      })
      if (duplicateNames.size > 0) {
        showToast(
          `ROI 区域名称重复：${[...duplicateNames].join('、')} — 同一通道内的区域名称必须唯一`,
          false,
        )
        return null
      }

      const streamTargets = edges
        .filter(e => e.source === roiNode.id && e.sourceHandle === 'roi-out' && e.targetHandle === 'roi-in')
        .map(e => nodes.find(n => n.id === e.target))
        .filter((n): n is Node => n?.type === 'stream')
      if (streamTargets.length !== 1) {
        showToast('已配置区域的 ROI 节点必须连接且只能连接一个视频流节点', false)
        return null
      }
      const inferenceConfig = inferenceRoiConfig(
        (streamTargets[0].data as Record<string, unknown>).inference_roi,
      )
      if (inferenceConfig && inferenceRoiRestrictsResults(inferenceConfig.mode)) {
        const outside = zones.some(zone => zone.polygon.some(point => {
          const x = Number(point[0]), y = Number(point[1])
          return !inferenceRoiContainsPoint(inferenceConfig, x, y)
        }))
        if (outside) {
          showToast('结果受限模式下，业务 ROI 必须完全位于推理 ROI 内；请打开业务 ROI 节点调整红色越界区域', false)
          return null
        }
      }
    }

    // 同一视频流下的模型可以全部不接后处理；若接，则必须全部汇入同一个逻辑节点。
    for (const stream of nodes.filter(n => n.type === 'stream')) {
      const streamModelNodes = edges
        .filter(e => e.source === stream.id && e.sourceHandle === 'stream-out')
        .map(e => nodes.find(n => n.id === e.target))
        .filter((n): n is Node => n?.type === 'model')
      if (streamModelNodes.length === 0) continue

      const usedModelIds = new Set<string>()
      for (const modelNode of streamModelNodes) {
        const modelId = String((modelNode.data as Record<string, unknown>).id ?? '').trim()
        const idError = validateModelId(modelId)
        const channelId = Number((stream.data as Record<string, unknown>).channel_id ?? 0)
        if (idError) {
          showToast(`Ch.${channelId} 模型 ID 无效：${idError}`, false)
          return null
        }
        if (usedModelIds.has(modelId)) {
          showToast(`Ch.${channelId} 模型 ID 重复：${modelId} — 同一通道内必须唯一`, false)
          return null
        }
        usedModelIds.add(modelId)
      }

      const logicTargets = streamModelNodes.map(modelNode =>
        edges.find(e => e.source === modelNode.id && e.sourceHandle === 'logic-out')?.target ?? '')
      const connectedTargets = logicTargets.filter(Boolean)
      if (connectedTargets.length > 0 &&
          (connectedTargets.length !== logicTargets.length || new Set(connectedTargets).size !== 1)) {
        showToast(`Ch.${Number((stream.data as Record<string, unknown>).channel_id ?? 0)} 的模型必须全部不接后处理，或全部连接到同一个逻辑节点`, false)
        return null
      }
    }

    for (const globalNode of nodes.filter(node => node.type === 'globalLogic')) {
      const data = globalNode.data as Record<string, unknown>
      if (!String(data.logic ?? '').trim()) {
        showToast('存在尚未选择模块的全局逻辑节点', false)
        return null
      }
      if (!String(data.instance_id ?? '').trim()) {
        showToast(`全局逻辑 ${String(data.logic)} 缺少稳定实例 ID`, false)
        return null
      }
    }

    const configuredChannelLogics = nodes
      .filter(node => node.type === 'logic')
      .map(node => String((node.data as Record<string, unknown>).logic ?? '').trim())
      .filter(Boolean)
    const configuredGlobalLogics = nodes
      .filter(node => node.type === 'globalLogic')
      .map(node => String((node.data as Record<string, unknown>).logic ?? '').trim())
      .filter(Boolean)
    if (configuredChannelLogics.length > 0 || configuredGlobalLogics.length > 0) {
      if (logicCatalog.status !== 'ready') {
        showToast(logicCatalog.status === 'loading'
          ? '正在核对当前应用的 Logic 清单，请稍后再保存'
          : '无法读取当前应用的 Logic 清单，不能保存', false)
        return null
      }
      const invalidChannel = configuredChannelLogics.find(name => !logicCatalog.channel.includes(name))
      if (invalidChannel) {
        showToast(`通道 Logic 不存在：${invalidChannel}。请重新选择后再保存`, false)
        return null
      }
      const invalidGlobal = configuredGlobalLogics.find(name => !logicCatalog.global.includes(name))
      if (invalidGlobal) {
        showToast(`全局 Logic 不存在：${invalidGlobal}。请重新选择后再保存`, false)
        return null
      }
    }

    for (const reportNode of nodes.filter(node => node.type === 'report')) {
      const data = reportNode.data as Record<string, unknown>
      const policy = data.report_policy && typeof data.report_policy === 'object'
        ? data.report_policy as Record<string, unknown> : {}
      const delivery = Array.isArray(policy.deliveries)
        ? policy.deliveries[0] as Record<string, unknown> | undefined : undefined
      if (policy.enabled === false || delivery?.enabled === false) continue
      if (!delivery || !String(delivery.connection_id ?? '').trim()
          || !String(delivery.contract_id ?? '').trim()
          || !String(delivery.contract_revision ?? '').trim()) {
        showToast('存在已开启但未完整选择“接口模板 + 投递连接”的上报节点', false)
        return null
      }
      const media = Array.isArray(delivery.media) ? delivery.media : []
      if (data.logic_kind === 'global'
          && (media.includes('annotated_image') || media.includes('raw_image'))) {
        const imageSelection = policy.image_selection && typeof policy.image_selection === 'object'
          && !Array.isArray(policy.image_selection)
          ? policy.image_selection as Record<string, unknown> : {}
        if (String(imageSelection.mode ?? 'connected') === 'selected') {
          const selectedChannels = Array.isArray(imageSelection.channel_ids)
            ? [...new Set(imageSelection.channel_ids.map(Number))] : []
          if (selectedChannels.length === 0
              || selectedChannels.some(channelId => !channelIds.includes(channelId))) {
            showToast('指定告警图片来源时，请至少选择一路当前应用中的有效通道', false)
            return null
          }
        }
      }
      if (data.logic_kind === 'global' && media.includes('video')) {
        const videoChannelId = Number(data.media_source_channel_id ?? -1)
        if (!channelIds.includes(videoChannelId)) {
          showToast('存在已开启事件视频但未选择有效“事件视频来源通道”的全局上报节点', false)
          return null
        }
      }
    }

    const result = graphToConfig(nodes, edges, roiZones, globalSettings)
    if (!result) { showToast('配置生成失败', false); return null }
    return result
  }

  // ── 保存（写入当前文件 currentFile）──
  const handleSave = async (): Promise<boolean> => {
    if (configConflict || configSyncError) { showToast('底层配置已变化或读取失败，请先同步，或另存为保留当前修改', false); return false }
    const result = buildConfig()
    if (!result || !appName) return false
    const writtenSignature = histSig(makeHistorySnap())
    setSaving(true)
    try {
      const latest = await readBoardConfig(appName, currentFile)
      if (remoteConfig.current && configSignature(latest) !== remoteConfig.current.signature) {
        if (latest) remoteConfig.current.value = latest as Record<string, unknown>
        setConfigConflict(true)
        throw new Error('底层配置已变化，已保留编辑内容，请先重新同步')
      }
      if (currentFile === 'assets/config.json') {
        await saveConfig(appName, result.config)
      } else {
        await saveConfigFile(appName, currentFile, result.config)
      }
      remoteConfig.current = { signature: configSignature(result.config), value: result.config }
      setConfigConflict(false); markClean(writtenSignature)
      saveLastConfig(appName, cfgBase(currentFile))   // 让「程序管理」返回后默认选中刚保存的这份配置
      showToast(`保存成功 ✓（${cfgBase(currentFile)}）`)
      return true
    } catch (e: unknown) {
      showToast(`保存失败: ${apiErrorMessage(e)}`, false)
      return false
    } finally { setSaving(false) }
  }

  // ── 另存为一份新配置文件，并切到该文件继续编辑（不影响原文件）──
  const handleSaveAs = async () => {
    const result = buildConfig()
    if (!result || !appName) return
    const writtenSignature = histSig(makeHistorySnap())
    const input = window.prompt('另存为新配置文件名（保存到 assets/ 下，省略 .json 会自动补全）：', suggestCopyName(currentFile))
    if (input == null) return
    let fname = input.trim().replace(/\\/g, '/').split('/').pop() ?? ''
    if (!fname) { showToast('文件名不能为空', false); return }
    if (!fname.toLowerCase().endsWith('.json')) fname += '.json'
    const path = `assets/${fname}`
    if (importFiles.includes(path) || path === 'assets/config.json') {
      if (!window.confirm(`${fname} 已存在，覆盖它？`)) return
    }
    setSaving(true)
    try {
      const r = await saveConfigFile(appName, path, result.config)
      remoteConfig.current = { signature: configSignature(result.config), value: result.config }
      setConfigReady(true); setConfigConflict(false)
      setCurrentFile(r.path)                       // 切到新文件：后续「保存」写到它
      markClean(writtenSignature)
      saveLastConfig(appName, cfgBase(r.path))     // 让「程序管理」返回后默认选中这份副本
      showToast(`已另存为 ${fname}，现在编辑的是这份副本`)
      try { setImportFiles(await fetchConfigFiles(appName)) } catch { /* 列表刷新失败不致命 */ }
    } catch (e: unknown) {
      showToast(`另存失败: ${apiErrorMessage(e)}`, false)
    } finally { setSaving(false) }
  }

  // ── 导出当前配置到本地（浏览器下载）──
  const handleExport = () => {
    const result = buildConfig()
    if (!result) return
    const fileName = cfgBase(currentFile)
    const blob = new Blob([JSON.stringify(result.config, null, 2)], { type: 'application/json' })
    const url  = URL.createObjectURL(blob)
    const a    = document.createElement('a')
    a.href = url
    a.download = fileName
    document.body.appendChild(a)
    a.click()
    a.remove()
    URL.revokeObjectURL(url)
    showToast(`已导出 ${fileName}`)
  }

  // 返回程序管理：有未保存改动 → 弹「是否保存配置」(保存并离开 / 不保存离开 / 取消)
  const handleBack = () => {
    guardDraft('离开', '程序管理', () => navigate('/'))
  }

  const nodeColor = (n: Node) => {
    if (n.type === 'stream') return '#2563eb'
    if (n.type === 'model')  return '#16a34a'
    if (n.type === 'roi')    return '#ea580c'
    if (n.type === 'logic')  return '#9333ea'
    if (n.type === 'globalLogic') return '#0891b2'
    return '#dc2626'
  }

  return (
    <div className="editor-page" ref={editorPageRef}>
      {switching && <dialog ref={openDialog} className="import-dialog draft-dialog" aria-label="正在切换配置"
        onCancel={event => event.preventDefault()}>正在切换配置…</dialog>}
      {toast && (
        <div className={`editor-toast ${toast.ok ? 'ok' : 'err'}`}>
          <span>{toast.msg}</span>
          {!toast.ok && (
            <button className="editor-toast-close" onClick={dismissToast} title="关闭">✕</button>
          )}
        </div>
      )}

      {/* Config files dialog: open / delete */}
      {showImport && (
        <div className="import-overlay" onClick={() => setShowImport(false)}>
          <div className="import-dialog" onClick={e => e.stopPropagation()}>
            <div className="import-header">
              配置文件（点击打开，🗑 删除）
              <button onClick={() => setShowImport(false)}>✕</button>
            </div>
            {importFiles.length === 0
              ? <div className="import-empty">未找到 JSON 文件</div>
              : importFiles.map(f => (
                  <div key={f} className="import-file-row">
                    <button className="import-file-btn" onClick={() => {
                      setShowImport(false)
                      guardDraft('切换', cfgBase(f), () => handleImportFile(f))
                    }}>{cfgBase(f)}</button>
                    <button className="import-del-btn" title="删除该配置文件"
                            onClick={() => handleDeleteFile(f)}>🗑</button>
                  </div>
                ))
            }
            <button className="import-new-btn" onClick={handleNewFile}>➕ 新建配置文件</button>
          </div>
        </div>
      )}

      {leavePrompt && (
        <dialog ref={openDialog} className="import-dialog draft-dialog" aria-label="有未保存的改动"
          onCancel={event => { event.preventDefault(); if (!saving) setLeavePrompt(null) }}>
            <div className="import-header">有未保存的改动</div>
            <p style={{ padding: '0 16px' }}>当前文件 <b>{cfgBase(currentFile)}</b> 有未保存的修改。前往 {leavePrompt.destination} 前是否保存？</p>
            {toast && !toast.ok && <p className="draft-error" role="alert">{toast.msg}</p>}
            <div className="draft-actions">
              <button className="tb-btn" autoFocus disabled={saving} onClick={() => setLeavePrompt(null)}>取消</button>
              <button className="tb-btn" disabled={saving} onClick={() => {
                setLeavePrompt(null)
                void leavePrompt.proceed()
              }}>不保存{leavePrompt.action}</button>
              <button className="tb-btn save" disabled={saving} onClick={async () => {
                if (await handleSave()) {
                  setLeavePrompt(null)
                  await leavePrompt.proceed()
                }
              }}>{saving ? '保存中…' : `保存并${leavePrompt.action}`}</button>
            </div>
        </dialog>
      )}

      {/* Toolbar */}
      <div className="editor-toolbar">
        <input
          ref={localConfigInputRef}
          type="file"
          accept=".json,application/json"
          style={{ display: 'none' }}
          onChange={handleLocalConfigFile}
        />
        <button className="tb-btn" onClick={handleBack}>← 返回</button>
        <span className="tb-title">
          <span className="tb-app-name">{appName ? `配置: ${appName}` : '流程编辑器'}</span>
          {appName && <span className="tb-file" title={`当前编辑的文件：${currentFile}`}>📄 {cfgBase(currentFile)}</span>}
          {dirty && <span className="tb-dirty" title="有未保存的改动">● 未保存</span>}
        </span>
        <div className="tb-actions">
          <button className="tb-btn" onClick={() => setShowIntegrations(true)}>🔌 应用集成</button>
          <button className="tb-btn" onClick={handleNewFile} disabled={saving}>➕ 新建</button>
          <button className="tb-btn import" onClick={handleImportClick}>📂 配置文件</button>
          <button className="tb-btn import" onClick={() => localConfigInputRef.current?.click()} disabled={saving}>
            ⬆ 本地导入
          </button>
          <button className="tb-btn" onClick={handleExport} disabled={saving}>⬇ 导出</button>
          <button className="tb-btn" onClick={handleSaveAs} disabled={saving}>🗐 另存为</button>
        </div>
        <button className="tb-btn save" onClick={handleSave} disabled={saving}>
          {saving ? '保存中…' : '💾 保存'}
        </button>
      </div>

      <ConfigSyncNotice error={configSyncError || resourceSyncError} conflict={configConflict} onReload={() => {
        if (remoteConfig.current) applyConfig(remoteConfig.current.value)
      }} />
      {/* Draggable node palette */}
      <div className="node-palette">
        <span className="palette-label">点击添加或拖入画布：</span>
        {PALETTE_NODES.map(p => (
          <button type="button"
            key={p.type}
            className={`palette-chip ${p.cls}`}
            draggable
            onClick={() => {
              const bounds = editorMainRef.current?.querySelector('.flow-container')?.getBoundingClientRect()
              if (bounds) addPaletteNode(p.type, { x: bounds.left + bounds.width / 2, y: bounds.top + bounds.height / 2 })
            }}
            onDragStart={e => {
              dragNodeTypeRef.current = p.type
              e.dataTransfer.setData('application/reactflow', p.type)
              e.dataTransfer.setData('text/plain', p.type)
              e.dataTransfer.effectAllowed = 'copy'
            }}
            onDragEnd={() => { dragNodeTypeRef.current = null }}
          >
            {p.icon} {p.label}
          </button>
        ))}
      </div>

      {/* Canvas + config sidebar */}
      <div className="editor-main" ref={editorMainRef}>
        <div
          className="flow-container"
          onDropCapture={onDrop}
          onDragOverCapture={onDragOver}
        >
          <ReactFlow
            nodes={nodes}
            edges={edges}
            onNodesChange={onNodesChange}
            onEdgesChange={onEdgesChange}
            onConnect={onConnect}
            onInit={setRfInstance}
            nodeTypes={nodeTypes}
            deleteKeyCode={leavePrompt || switching ? null : 'Delete'}
            proOptions={{ hideAttribution: true }}
            selectionOnDrag={true}
            selectionMode={SelectionMode.Partial}
            panOnDrag={[1, 2]}
            minZoom={0.05}
          >
            <Background color="#2e3352" gap={20} size={1} />
            <Controls />
            <MiniMap nodeColor={nodeColor} maskColor="rgba(15,17,23,0.8)" />
            {nodes.length === 0 && (
              <Panel position="top-center">
                <div className="canvas-empty-hint">
                  从上方添加 <strong style={{color:'#3b82f6'}}>视频流</strong> 即可形成纯显示通道；
                  <strong style={{color:'#16a34a'}}> YOLO推理</strong>、
                  <strong style={{color:'#ea580c'}}> ROI区域</strong>、
                  <strong style={{color:'#9333ea'}}>逻辑函数</strong>和
                  <strong style={{color:'#0891b2'}}>全局逻辑</strong>、
                  <strong style={{color:'#dc2626'}}>上报配置</strong>均按需连接。
                  <br />
                  <span style={{ opacity: 0.85 }}>
                    ROI 直接连接视频流且不依赖模型；传统 CV 可把视频流直接连接到逻辑函数。
                  </span>
                </div>
              </Panel>
            )}
          </ReactFlow>
        </div>

        {/* Right config sidebar */}
        <div className={`editor-sidebar${selectedNode ? ' has-selection' : ''}`} style={{ width: rightPanelWidth }}>
          <div
            className="editor-panel-resizer editor-panel-resizer-right"
            role="separator"
            aria-label="调整右侧配置栏宽度"
            aria-orientation="vertical"
            aria-valuemin={RIGHT_PANEL_MIN}
            aria-valuemax={RIGHT_PANEL_MAX}
            aria-valuenow={Math.round(rightPanelWidth)}
            tabIndex={0}
            title="左右拖拽调整配置栏宽度"
            onPointerDown={event => beginPanelResize('right', event)}
            onPointerMove={movePanelResize}
            onPointerUp={endPanelResize}
            onPointerCancel={endPanelResize}
            onLostPointerCapture={endPanelResize}
            onKeyDown={event => resizePanelByKeyboard('right', event)}
          />
          <button className="tb-btn mobile-inspector-close" onClick={() =>
            setNodes(ns => ns.map(node => node.selected ? { ...node, selected: false } : node))}>收起节点属性</button>
          <NodeConfigPanel
            node={selectedNode}
            onUpdate={handleUpdateNodeData}
            channelIds={selectedReportChannelIds}
            allChannelIds={channelIds}
            globalInputs={selectedGlobalInputs}
            reportConfigJson={selectedReportConfig?.json ?? null}
            reportConfigPath={selectedReportConfig?.path ?? null}
            modelIdError={selectedModelIdError}
            modelChannelId={selectedNode?.type === 'model' ? (() => {
              const edge = edges.find(item => item.target === selectedNode.id && item.targetHandle === 'stream-in')
              const stream = edge ? nodes.find(item => item.id === edge.source && item.type === 'stream') : undefined
              return stream ? Number(stream.data.channel_id ?? 0) : undefined
            })() : undefined}
            globalTrackerType={String(globalSettings.tracker_type ?? 'sort')}
            globalTrackerEnable={Number(globalSettings.tracker_enable ?? 1)}
          />
        </div>
      </div>

      {showIntegrations && appName && <AppIntegrationModal appName={appName}
        onClose={() => setShowIntegrations(false)} onToast={showToast} />}

      {/* Bottom area: merged global settings panel + generated config preview */}
      <div
        className="editor-panel-resizer editor-panel-resizer-bottom"
        role="separator"
        aria-label="调整底部栏高度"
        aria-orientation="horizontal"
        aria-valuemin={BOTTOM_PANEL_MIN}
        aria-valuemax={BOTTOM_PANEL_MAX}
        aria-valuenow={Math.round(bottomPanelHeight)}
        tabIndex={0}
        title="上下拖拽调整高度；双击恢复内容自适应"
        onDoubleClick={() => setBottomMode(true)}
        onPointerDown={event => beginPanelResize('bottom', event)}
        onPointerMove={movePanelResize}
        onPointerUp={endPanelResize}
        onPointerCancel={endPanelResize}
        onLostPointerCapture={endPanelResize}
        onKeyDown={event => resizePanelByKeyboard('bottom', event)}
      />
      <div className="editor-mobile-tabs">
        {(['global', 'json'] as const).map(panel => <button key={panel} className="tb-btn"
          aria-expanded={mobilePanel === panel} onClick={() => setMobilePanel(value => value === panel ? null : panel)}>
          {panel === 'global' ? '全局设置' : '配置 JSON'}
        </button>)}
      </div>
      <div className="editor-bottom" data-mobile-panel={mobilePanel ?? 'closed'} data-sizing={bottomPanelAuto ? 'auto' : 'manual'} style={{ height: bottomPanelHeight }}>
        <GlobalSettingsPanel settings={globalSettings} onChange={setGlobalSettings} onContentHeightChange={fitBottomContent} />
        <ConfigPreviewPanel fileName={cfgBase(currentFile)} json={previewJson} />
      </div>
    </div>
  )
}
