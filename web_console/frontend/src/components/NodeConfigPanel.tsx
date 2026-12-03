/**
 * NodeConfigPanel — 右侧侧边栏，单击节点后显示该节点的完整配置表单。
 * 表单数据通过 onUpdate(nodeId, patch) 回调写回父组件的 nodes 状态。
 */

import { useState, useEffect, type ReactNode } from 'react'
import { Node } from '@xyflow/react'
import { useEditorStore }  from '../store/editorStore'
import { useConsoleStore } from '../store/consoleStore'
import { useROIStore, type Zone } from '../store/roiStore'
import {
  fetchAppLogics, uploadAsset, deleteAsset,
  type LogicDef, type LogicParam,
} from '../api/client'
import { getSrcType, isFilePlaybackSource, networkVideoProtocol, SRC_TYPES } from '../utils/streamSource'
import { MODEL_ID_MAX_LENGTH, validateModelId } from '../utils/modelId'
import { FALLBACK_MODEL_TYPES, isDepthModel, modelCapabilities } from '../models/capabilities'
import AssetPicker         from './AssetPicker'
import NumberField         from './NumberField'
import ReportForm          from './ReportForm'
import InferenceROIEditor  from './InferenceROIEditor'
import ModelInformation from './ModelInformation'
import './NodeConfigPanel.css'
import { configSignature, useAutoSync } from '../hooks/useAutoSync'
import ConfigSyncNotice from './ConfigSyncNotice'

// Stable empty-array constant — MUST NOT be an inline `[]` literal inside a Zustand selector,
// because `useSyncExternalStore` compares snapshots with Object.is on every render.
// An inline `[]` returns a new reference each time, causing an infinite re-render loop.
const EMPTY_ZONES: Zone[] = []

// 切到 RTSP 时的默认地址
const DEFAULT_RTSP_URL = 'rtsp://admin:jndxc301@192.168.2.150/Streaming/Channels/101'
const DEFAULT_USB_DEVICE = '/dev/video81'

interface Props {
  node: Node | null
  onUpdate: (nodeId: string, patch: Record<string, unknown>) => void
  channelIds?: number[]
  allChannelIds?: number[]
  globalInputs?: { channelId: number; logic: string }[]
  reportConfigJson?: string | null
  reportConfigPath?: string | null
  modelIdError?: string | null
  modelChannelId?: number
  globalTrackerType?: string
  globalTrackerEnable?: number
}

// ── Header label per type ────────────────────────────────────────────────────
const NODE_TITLES: Record<string, [string, string]> = {
  stream: ['◈', '视频流节点'],
  model:  ['🧠', 'YOLO推理节点'],
  roi:    ['◆', '业务 ROI 节点'],
  logic:  ['⚡', '逻辑函数节点'],
  report: ['📡', '上报配置节点'],
  globalLogic: ['⬡', '全局逻辑节点'],
}

const HEADER_CLASS: Record<string, string> = {
  stream: 'header-stream',
  model:  'header-model',
  roi:    'header-roi',
  logic:  'header-logic',
  report: 'header-report',
  globalLogic: 'header-global-logic',
}

export default function NodeConfigPanel({
  node, onUpdate, channelIds = [], allChannelIds = [], globalInputs = [],
  reportConfigJson = null, reportConfigPath = null, modelIdError = null, modelChannelId,
  globalTrackerType = 'sort', globalTrackerEnable = 1,
}: Props) {
  if (!node) {
    return (
      <div className="ncp ncp-empty">
        <div className="ncp-empty-icon">☰</div>
        <div className="ncp-empty-text">单击画布中的节点<br />可在此处查看 / 编辑配置</div>
      </div>
    )
  }

  const [icon, title] = NODE_TITLES[node.type ?? ''] ?? ['⬡', '节点']
  const headerCls = HEADER_CLASS[node.type ?? ''] ?? ''

  return (
    <div className={`ncp ${node.type === 'report' ? 'ncp-report' : ''}`}>
      <div className={`ncp-header ${headerCls}`}>
        <span>{icon}</span>
        <span>{title}</span>
        <span className="ncp-node-id">#{node.id.split('-')[1]}</span>
      </div>

      <div className="ncp-body">
        {node.type === 'stream' && <StreamForm node={node} onUpdate={onUpdate}
          globalTrackerType={globalTrackerType} globalTrackerEnable={globalTrackerEnable} />}
        {node.type === 'model'  && <ModelForm   node={node} onUpdate={onUpdate}
          duplicateIdError={modelIdError} channelId={modelChannelId} />}
        {node.type === 'logic'  && <LogicForm   node={node} onUpdate={onUpdate} />}
        {node.type === 'globalLogic' &&
          <GlobalLogicForm node={node} onUpdate={onUpdate} inputs={globalInputs} />}
        {node.type === 'report' && <ReportForm node={node} onUpdate={onUpdate}
          channelIds={channelIds} allChannelIds={allChannelIds}
          configJson={reportConfigJson} configPath={reportConfigPath} />}
        {node.type === 'roi'    && <ROIInfo     node={node} />}
      </div>
    </div>
  )
}

function GlobalLogicForm({ node, onUpdate, inputs }: {
  node: Node
  onUpdate: Props['onUpdate']
  inputs: { channelId: number; logic: string }[]
}) {
  const appName = useEditorStore(state => state.appName)
  const [definitions, setDefinitions] = useState<LogicDef[]>([])
  const [channelDefinitions, setChannelDefinitions] = useState<LogicDef[]>([])
  const [catalogError, setCatalogError] = useState('')
  const syncError = useAutoSync(() => fetchAppLogics(appName), value => {
    if (value.error) throw new Error(value.error)
    setDefinitions(current => configSignature(current) === configSignature(value.global_logics) ? current : value.global_logics)
    setChannelDefinitions(current => configSignature(current) === configSignature(value.channel_logics) ? current : value.channel_logics)
    setCatalogError('')
  }, { enabled: !!appName, scope: appName, immediate: false, intervalMs: 5000 })

  useEffect(() => {
    let cancelled = false
    setDefinitions([])
    setChannelDefinitions([])
    setCatalogError('')
    if (!appName) return () => { cancelled = true }
    fetchAppLogics(appName)
      .then(result => {
        if (!cancelled) {
          setDefinitions(result.global_logics)
          setChannelDefinitions(result.channel_logics)
        }
      })
      .catch(() => {
        if (!cancelled) setCatalogError('无法读取当前应用的全局逻辑清单')
      })
    return () => { cancelled = true }
  }, [appName])

  const data = node.data as Record<string, unknown>
  const logic = String(data.logic ?? '')
  const definition = definitions.find(item => item.name === logic)
  const selectLogic = (name: string) => {
    const selected = definitions.find(item => item.name === name)
    const parameters: Record<string, unknown> = {}
    ;(selected?.params ?? []).forEach(param => {
      if (param.default !== undefined) parameters[param.key] = param.default
    })
    onUpdate(node.id, { logic: name, logic_parameters: parameters })
  }

  return <div className="ncp-form">
    <label className="node-toggle">
      <input type="checkbox" checked={data.enable !== false}
        onChange={event => onUpdate(node.id, { enable: event.target.checked })} />
      启用此全局逻辑
    </label>
    <F label="全局逻辑实例 ID">
      <input value={String(data.instance_id ?? '')}
        onChange={event => onUpdate(node.id, { instance_id: event.target.value })} />
    </F>
    <F label="全局逻辑（从当前应用动态读取）">
      <select value={logic} disabled={definitions.length === 0}
        onChange={event => selectLogic(event.target.value)}>
        <option value="">（未选择全局逻辑）</option>
        {definitions.map(item => <option key={item.name} value={item.name}>
          {item.label ? `${item.label}（${item.name}）` : item.name}
        </option>)}
        {logic && !definitions.some(item => item.name === logic) &&
          <option value={logic}>{logic}（⚠ 不在当前应用清单）</option>}
      </select>
    </F>
    <ConfigSyncNotice error={catalogError || syncError} />
    <F label="无更新兜底周期（毫秒）">
      <NumberField min={10} def={200} value={data.poll_interval_ms}
        onChange={value => onUpdate(node.id, { poll_interval_ms: value ?? 200 })} />
    </F>
    <div className="ncp-hint">通道发布新结果时会立即运行；该周期只用于无新结果时的定时任务。</div>
    <div className="ncp-section-label">已连接的通道数据契约</div>
    {inputs.length === 0
      ? <div className="ncp-hint">尚未连接单通道逻辑；该节点仍可由 C++ 或参数自行选择通道。</div>
      : inputs.map(input => {
          const source = channelDefinitions.find(item => item.name === input.logic)
          const outputs = source?.outputs ?? []
          const parameters = source?.params ?? []
          return <div key={`${input.channelId}:${input.logic}`} className="ncp-global-input">
            <strong>通道 {input.channelId} · {source?.label || input.logic}</strong>
            <small>公开变量：{outputs.length
              ? outputs.map(output => `${output.label || output.key} (${output.type})`).join('、')
              : '未声明 outputs'}</small>
            <small>逻辑参数：{parameters.length
              ? parameters.map(param => param.label || param.key).join('、')
              : '无'}</small>
          </div>
        })}
    <LogicParameterFields node={node} params={definition?.params ?? []} onUpdate={onUpdate} />
  </div>
}

// ─────────────────────────────────────────────────────────────────────────────
// Helper: generic field wrapper
// ─────────────────────────────────────────────────────────────────────────────
function F({ label, children }: { label: string; children: ReactNode }) {
  return (
    <div className="node-field">
      <label>{label}</label>
      {children}
    </div>
  )
}

// ─────────────────────────────────────────────────────────────────────────────
// 资源导入：重名提示覆盖，不覆盖则后端另存为 _copy；成功后刷新列表并自动选中。
// ─────────────────────────────────────────────────────────────────────────────
function useAssetUpload() {
  const appName    = useEditorStore(s => s.appName)
  const loadAssets = useEditorStore(s => s.loadAssets)
  const [busy, setBusy]         = useState<string | null>(null)   // 正在上传的字段名
  const [progress, setProgress] = useState(0)                     // 该字段的上传进度 0–100

  const upload = async (
    field: string,
    file: File,
    existing: string[],                 // 同类已有文件（用于重名判断）
    onDone: (path: string) => void,     // 写回节点字段（自动选中）
  ) => {
    if (!appName) { window.alert('未选择程序，无法导入'); return }
    const dup = existing.some(p => (p.split('/').pop() ?? p) === file.name)
    let overwrite = false
    if (dup) {
      overwrite = window.confirm(
        `assets/ 下已存在同名文件「${file.name}」。\n\n` +
        `确定 = 覆盖原文件\n取消 = 保留原文件，另存为副本（文件名加 _copy）`,
      )
    }
    setBusy(field)
    setProgress(0)
    try {
      const r = await uploadAsset(appName, file, overwrite, pct => setProgress(pct))
      await loadAssets(appName)         // 刷新下拉列表
      onDone(r.path)                    // 自动选中刚导入的文件
      if (r.renamed) window.alert(`原文件已保留，新文件另存为 ${r.name}`)
    } catch (e: unknown) {
      const msg = (e as { response?: { data?: { detail?: string } } })?.response?.data?.detail
        ?? (e instanceof Error ? e.message : String(e))
      window.alert(`导入失败：${msg}`)
    } finally {
      setBusy(null)
      setProgress(0)
    }
  }

  return { busy, progress, upload }
}

// ─────────────────────────────────────────────────────────────────────────────
// 资源删除：确认后删除远端 RK3588 上的文件，刷新列表，若删除的是当前选中项则清空。
// ─────────────────────────────────────────────────────────────────────────────
function useAssetDelete(currentValue: string, onChange: (v: string) => void) {
  const appName    = useEditorStore(s => s.appName)
  const loadAssets = useEditorStore(s => s.loadAssets)

  const del = async (path: string) => {
    if (!appName) throw new Error('未选择程序')
    await deleteAsset(appName, path)
    await loadAssets(appName)
    if (path === currentValue) onChange('')
  }

  return del
}

// ─────────────────────────────────────────────────────────────────────────────
// Stream form
// ─────────────────────────────────────────────────────────────────────────────
function StreamForm({ node, onUpdate, globalTrackerType, globalTrackerEnable }: {
  node: Node
  onUpdate: Props['onUpdate']
  globalTrackerType: string
  globalTrackerEnable: number
}) {
  const assets  = useEditorStore(s => s.assets)
  const assetsReady = useEditorStore(s => s.assetsStatus === 'ready'
    && s.assetsForApp === s.appName)
  const { busy, progress, upload } = useAssetUpload()
  const d   = node.data as Record<string, unknown>
  const set = (k: string, v: unknown) => onUpdate(node.id, { [k]: v })
  const configuredTrackerType = String(d.tracker_type ?? '')
  const effectiveTrackerType = configuredTrackerType || globalTrackerType || 'sort'
  const effectiveTrackerEnabled = d.tracker_enable == null || Number(d.tracker_enable) < 0
    ? !!globalTrackerEnable : Number(d.tracker_enable) !== 0

  const videoPath = String(d.url ?? '')
  const deleteAsset_ = useAssetDelete(videoPath, v => set('url', v))
  const srcType = getSrcType(d)

  const setSrcType = (type: string) => {
    const patch: Record<string, unknown> = { src_type: type }
    const cur = String(d.url ?? '')
    const networkUrl = networkVideoProtocol(cur)
    if (type === 'rtsp') {
      patch.url = networkUrl || cur.startsWith('/') ? cur : DEFAULT_RTSP_URL
      patch.video_enc = d.video_enc ?? 'h264'
    }
    if (type === 'usb')  { patch.device = d.device ?? DEFAULT_USB_DEVICE }
    if (type === 'file') {
      patch.url = networkUrl ? '' : cur
      patch.loop = d.loop ?? true
    }
    onUpdate(node.id, patch)
  }

  return (
    <div className="ncp-form">
      <label className="node-toggle ncp-top-toggle">
        <input type="checkbox" checked={d.enable == null || !!d.enable}
          onChange={e => set('enable', e.target.checked)} />
        启用通道
      </label>
      <div className="ncp-hint">关闭后整路视频、模型和业务逻辑停止；仅关闭推理请使用模型节点开关。</div>
      <F label="通道编号 (channel_id)">
        <NumberField min="0" def={0} value={d.channel_id} onChange={v => set('channel_id', v ?? 0)} />
      </F>

      <F label="通道线程数（空 = 使用全局）">
        <NumberField allowEmpty integerOnly min={1} step={1} placeholder="全局"
          value={d.threads == null || Number(d.threads) < 0 ? undefined : d.threads}
          onChange={v => set('threads', v)} />
      </F>

      <F label="推理/业务最大 FPS（空 = 继承全局）">
        <NumberField
          allowEmpty
          integerOnly
          min={1}
          step={1}
          placeholder="继承全局最大 FPS"
          value={d.max_fps == null || Number(d.max_fps) <= 0 ? undefined : d.max_fps}
          onChange={v => set('max_fps', v)}
        />
      </F>
      <F label="输入类型">
        <select value={srcType} onChange={e => setSrcType(e.target.value)}>
          {!srcType && <option value="" disabled>请选择视频源类型（src_type 必填）…</option>}
          {SRC_TYPES.map(t => <option key={t.value} value={t.value}>{t.label}</option>)}
        </select>
      </F>
      {!srcType && (
        <div style={{ color: '#f59e0b', fontSize: 12, marginTop: -6, marginBottom: 6 }}>
          ⚠ 该配置未指定视频源类型，请在上方选择（已取消按地址自动识别）。
        </div>
      )}

      {srcType === 'rtsp' && <>
        <F label="视频地址（RTSP、RTSPS、HTTP、HTTPS 或本地绝对路径）">
          <input
            value={String(d.url ?? '')}
            onChange={e => set('url', e.target.value)}
            placeholder="rtsp://user:pass@192.168.1.x/stream"
          />
        </F>
        {!/^(?:https?:\/\/|\/)/.test(String(d.url ?? '')) && <F label="RTSP 编码格式">
          <select value={String(d.video_enc ?? 'h264')} onChange={e => set('video_enc', e.target.value)}>
            <option value="h264">H.264</option>
            <option value="h265">H.265</option>
          </select>
        </F>}
      </>}

      {srcType === 'usb' && <>
        <F label="设备路径">
          <input
            value={String(d.device ?? DEFAULT_USB_DEVICE)}
            onChange={e => set('device', e.target.value)}
            placeholder={DEFAULT_USB_DEVICE}
          />
        </F>
        <F label="采集分辨率">
          <select
            value={`${Number(d.usb_width ?? 0)}x${Number(d.usb_height ?? 0)}`}
            onChange={e => {
              const [w, h] = e.target.value.split('x').map(Number)
              onUpdate(node.id, { usb_width: w, usb_height: h })
            }}>
            {!['0x0', '1280x720', '640x480', '1280x960', '1920x1080'].includes(`${Number(d.usb_width ?? 0)}x${Number(d.usb_height ?? 0)}`) &&
              <option value={`${Number(d.usb_width ?? 0)}x${Number(d.usb_height ?? 0)}`}>自定义</option>}
            <option value="0x0">自动（1280×720 @ 15 FPS）</option>
            <option value="1280x720">1280×720 @ 15 FPS</option>
            <option value="640x480">640×480 @ 30 FPS</option>
            <option value="1280x960">1280×960 @ 10 FPS</option>
            <option value="1920x1080">1920×1080 @ 5 FPS</option>
          </select>
        </F>
        <div className="node-row">
          <F label="USB 自定义宽度（0=自动）"><NumberField min={0} integerOnly value={d.usb_width ?? 0} onChange={v => set('usb_width', v ?? 0)} /></F>
          <F label="USB 自定义高度（0=自动）"><NumberField min={0} integerOnly value={d.usb_height ?? 0} onChange={v => set('usb_height', v ?? 0)} /></F>
        </div>
      </>}

      {srcType === 'file' && <>
        <F label="板端视频路径">
          <input aria-label="板端视频路径" value={videoPath} spellCheck={false}
            placeholder="/userdata/videos/现场录像.mp4"
            onChange={e => set('url', e.target.value)} />
        </F>
        <F label="或选择程序内的视频">
          <AssetPicker
            value={videoPath.startsWith('/') ? '' : videoPath}
            onChange={v => set('url', v)}
            options={assets.videos}
            verified={assetsReady}
            resourceLabel="视频文件"
            emptyHint="程序内暂无视频，可导入文件或填写上方路径"
            accept=".mp4,.avi,.mkv"
            uploading={busy === 'url'}
            progress={busy === 'url' ? progress : 0}
            onUpload={f => upload('url', f, assets.videos, p => set('url', p))}
            onDelete={deleteAsset_}
          />
        </F>
      </>}

      {isFilePlaybackSource(d) && (
        <label className="node-toggle">
          <input type="checkbox" checked={!!d.loop} onChange={e => set('loop', e.target.checked)} />
          循环播放
        </label>
      )}

      <InferenceROIEditor streamData={d} onChange={value => set('inference_roi', value)} />

      <div className="ncp-divider" />
      <div className="ncp-section-label">本视频流 Tracker（空 = 使用全局）</div>
      <div className="node-row">
        <F label="跟踪开关">
          <select value={d.tracker_enable == null || Number(d.tracker_enable) < 0 ? '' : String(Number(d.tracker_enable))}
            onChange={e => set('tracker_enable', e.target.value === '' ? undefined : Number(e.target.value))}>
            <option value="">使用全局</option>
            <option value="1">开启</option>
            <option value="0">关闭</option>
          </select>
        </F>
        <F label="跟踪算法">
          <select value={String(d.tracker_type ?? '')} onChange={e => set('tracker_type', e.target.value || undefined)}>
            <option value="">使用全局</option>
            <option value="sort">SORT</option>
            <option value="bytetrack">ByteTrack</option>
          </select>
        </F>
      </div>
      <div className="ncp-hint">
        当前生效：{effectiveTrackerEnabled
          ? `${effectiveTrackerType === 'bytetrack' ? 'ByteTrack' : 'SORT'}${configuredTrackerType ? '（本流覆盖）' : '（继承全局）'}`
          : '跟踪已关闭'}
      </div>

      {effectiveTrackerEnabled && effectiveTrackerType === 'sort' && <>
        <div className="ncp-section-label">SORT 参数</div>
        <div className="node-row">
          <F label="SORT 匹配 IOU">
            <NumberField allowEmpty step="0.05" min="0" max="1" placeholder="全局"
              value={d.tracker_iou_thresh} onChange={v => set('tracker_iou_thresh', v)} />
          </F>
          <F label="最大丢失帧">
            <NumberField allowEmpty placeholder="全局"
              value={d.tracker_max_miss} onChange={v => set('tracker_max_miss', v)} />
          </F>
        </div>
        <F label="轨迹确认命中数">
          <NumberField allowEmpty placeholder="全局"
            value={d.tracker_min_hits} onChange={v => set('tracker_min_hits', v)} />
        </F>
      </>}

      {effectiveTrackerEnabled && effectiveTrackerType === 'bytetrack' && <>
        <div className="ncp-section-label">ByteTrack 参数</div>
        <div className="node-row">
          <F label="高分关联 IOU">
            <NumberField allowEmpty step="0.05" min="0" max="1" placeholder="全局"
              value={d.tracker_iou_thresh} onChange={v => set('tracker_iou_thresh', v)} />
          </F>
          <F label="轨迹缓冲帧数">
            <NumberField allowEmpty placeholder="全局"
              value={d.tracker_max_miss} onChange={v => set('tracker_max_miss', v)} />
          </F>
        </div>
        <div className="node-row">
          <F label="轨迹确认命中数">
            <NumberField allowEmpty placeholder="全局"
              value={d.tracker_min_hits} onChange={v => set('tracker_min_hits', v)} />
          </F>
          <F label="低分检测阈值">
            <NumberField allowEmpty step="0.05" min="0" max="1" placeholder="全局"
              value={d.bytetrack_low_thresh} onChange={v => set('bytetrack_low_thresh', v)} />
          </F>
        </div>
        <F label="低分关联 IOU">
          <NumberField allowEmpty step="0.05" min="0" max="1" placeholder="全局"
            value={d.bytetrack_low_iou_thresh} onChange={v => set('bytetrack_low_iou_thresh', v)} />
        </F>
        <div className="ncp-hint">
          高分阈值使用模型节点的“置信阈值”；低分框只续接已有轨迹，不会单独产生结果。
        </div>
      </>}
    </div>
  )
}

// ─────────────────────────────────────────────────────────────────────────────
// Model form
// ─────────────────────────────────────────────────────────────────────────────
function ModelForm({ node, onUpdate, duplicateIdError, channelId }: {
  node: Node
  onUpdate: Props['onUpdate']
  duplicateIdError?: string | null
  channelId?: number
}) {
  const appName = useEditorStore(s => s.appName)
  const assets     = useEditorStore(s => s.assets)
  const assetsReady = useEditorStore(s => s.assetsStatus === 'ready'
    && s.assetsForApp === s.appName)
  const info       = useConsoleStore(s => s.info)
  const modelTypes = info?.known_model_types ?? FALLBACK_MODEL_TYPES
  const { busy, progress, upload } = useAssetUpload()

  const d   = node.data as Record<string, unknown>
  const set = (k: string, v: unknown) => onUpdate(node.id, { [k]: v })
  const modelId = String(d.id ?? '')
  const modelIdError = validateModelId(modelId) ?? duplicateIdError
  const deleteModel = useAssetDelete(String(d.model_path ?? ''), v => set('model_path', v))
  const deleteLabel = useAssetDelete(String(d.label_path ?? ''), v => set('label_path', v))
  const isRelativeDepth = modelCapabilities(String(d.model_type))?.relativeDepth === true
  const isDepth = isDepthModel(String(d.model_type))

  return (
    <div className="ncp-form">
      <label className="node-toggle ncp-top-toggle">
        <input type="checkbox" checked={d.enable !== false} onChange={e => set('enable', e.target.checked)} />
        启用 NPU 推理
      </label>

      <F label="模型业务 ID（通道内唯一 / OTA ID）">
        <input
          value={modelId}
          maxLength={MODEL_ID_MAX_LENGTH}
          spellCheck={false}
          autoComplete="off"
          aria-invalid={modelIdError ? 'true' : 'false'}
          className={modelIdError ? 'ncp-input-error' : ''}
          onChange={e => set('id', e.target.value)}
          onBlur={e => set('id', e.currentTarget.value.trim())}
          placeholder="person_detector"
        />
      </F>
      {modelIdError && <div className="ncp-field-error">⚠ {modelIdError}</div>}

      <F label="模型版本（OTA）">
        <input value={String(d.version ?? '')} onChange={e => set('version', e.target.value)} />
      </F>
      <div className="node-row">
        <F label="NPU 核心">
          <select value={String(d.npu_core ?? -1)} onChange={e => set('npu_core', +e.target.value)}>
            <option value="-1">自动</option>
            <option value="0">核心 0</option>
            <option value="1">核心 1</option>
            <option value="2">核心 2</option>
          </select>
        </F>
        <F label="模型类型">
          <select value={String(d.model_type ?? 'yolov8_det')} onChange={e => {
            const model_type = e.target.value
            onUpdate(node.id, { model_type, ...(isDepthModel(model_type) ? { label_path: '', detect_classes: [] } : {}) })
          }}>
            {modelTypes.map(t => <option key={t} value={t}>{t}</option>)}
          </select>
        </F>
      </div>

      <div className="ncp-hint">
        「自动」优先避开启用模型显式指定的核心；自动通道数等于可用核心数时各分一核，其余情况均衡共享。同核推理串行执行，增加线程不会提高该核心吞吐。改变分配后请检查运行日志中的核心池。
      </div>

      <F label="模型文件 (.rknn)">
        <AssetPicker
          value={String(d.model_path ?? '')}
          onChange={v => set('model_path', v)}
          options={assets.models}
          verified={assetsReady}
          resourceLabel="模型文件"
          emptyHint="该程序 assets/ 下暂无 .rknn 模型，请点「导入」上传"
          accept=".rknn"
          uploading={busy === 'model_path'}
          progress={busy === 'model_path' ? progress : 0}
          onUpload={f => upload('model_path', f, assets.models, p => set('model_path', p))}
          onDelete={deleteModel}
        />
      </F>

      <ModelInformation key={node.id} app={appName} path={String(d.model_path ?? '')}
        modelType={String(d.model_type ?? 'yolov8_det')} modelId={modelId}
        channelId={channelId} assetsRevision={assets} />

      {isDepth ? <div className="ncp-hint">{isRelativeDepth ? '输出相对逆深度，数值越大越近，无需标签文件；不能直接作为米制距离。选择不同尺寸的 RKNN 模型即可切换推理精度与速度，视频帧自动适配。整帧＋ROI 模式使用整帧深度，避免不同取景的相对值混合。' : '输出每个像素的估计深度（米），无需标签文件。可在业务逻辑中读取像素或区域距离。'}</div> : <>
      <F label="标签文件 (.txt)">
        <AssetPicker
          value={String(d.label_path ?? '')}
          onChange={v => set('label_path', v)}
          options={assets.labels}
          verified={assetsReady}
          resourceLabel="标签文件"
          emptyHint="该程序 assets/ 下暂无 .txt 标签文件，请点「导入」上传"
          accept=".txt"
          uploading={busy === 'label_path'}
          progress={busy === 'label_path' ? progress : 0}
          onUpload={f => upload('label_path', f, assets.labels, p => set('label_path', p))}
          onDelete={deleteLabel}
        />
      </F>

      <div className="node-row">
        <F label="置信阈值">
          <NumberField step="0.05" min="0" max="1" def={0.3}
            value={d.obj_thresh} onChange={v => set('obj_thresh', v ?? 0.3)} />
        </F>
        <F label="NMS 阈值">
          <NumberField step="0.05" min="0" max="1" def={0.45}
            value={d.nms_thresh} onChange={v => set('nms_thresh', v ?? 0.45)} />
        </F>
      </div>

      <F label="检测类别（空 = 全部）">
        <input
          value={((d.detect_classes as string[]) ?? []).join(', ')}
          onChange={e => set('detect_classes', e.target.value.split(',').map(s => s.trim()).filter(Boolean))}
          placeholder="person, car, ..."
        />
      </F>

      </>}
    </div>
  )
}

// ─────────────────────────────────────────────────────────────────────────────
// Logic form
// ─────────────────────────────────────────────────────────────────────────────
function LogicForm({ node, onUpdate }: { node: Node; onUpdate: Props['onUpdate'] }) {
  const appName = useEditorStore(s => s.appName)
  const [logicDefs, setLogicDefs] = useState<LogicDef[]>([])
  const [catalogLoading, setCatalogLoading] = useState(false)
  const [catalogError, setCatalogError] = useState<string | null>(null)
  const syncError = useAutoSync(() => fetchAppLogics(appName), value => {
    if (value.error) throw new Error(value.error)
    setLogicDefs(current => configSignature(current) === configSignature(value.channel_logics) ? current : value.channel_logics)
    setCatalogError(null)
  }, { enabled: !!appName && !catalogLoading, scope: appName, immediate: false, intervalMs: 5000 })

  useEffect(() => {
    let cancelled = false
    setLogicDefs([])
    setCatalogError(null)
    setCatalogLoading(false)
    if (!appName) return () => { cancelled = true }
    setCatalogLoading(true)
    fetchAppLogics(appName)
      .then(res => {
        if (cancelled) return
        setLogicDefs(res.channel_logics)
        setCatalogError(res.error ?? null)
      })
      .catch(() => {
        if (cancelled) return
        setLogicDefs([])
        setCatalogError('无法从后端读取当前应用的通道逻辑清单')
      })
      .finally(() => {
        if (!cancelled) setCatalogLoading(false)
      })
    return () => { cancelled = true }
  }, [appName])

  const d      = node.data as Record<string, unknown>
  const logic  = String(d.logic ?? '')
  const names  = logicDefs.map(x => x.name)
  const curDef = logicDefs.find(x => x.name === logic)
  const params = curDef?.params ?? []

  // 切换 logic：模块参数换成新 Schema 的默认集合，不能遗留旧 logic 的未知键。
  const selectLogic = (name: string) => {
    const def = logicDefs.find(x => x.name === name)
    const patch: Record<string, unknown> = { logic: name }
    const moduleParameters: Record<string, unknown> = {}
    ;(def?.params ?? []).forEach(p => {
      if (p.default !== undefined) moduleParameters[p.key] = p.default
    })
    patch.logic_parameters = moduleParameters
    onUpdate(node.id, patch)
  }

  return (
    <div className="ncp-form">
      {/* 逻辑名称只能从当前应用动态返回的清单里选，不允许手动输入新名字 ——
          逻辑的"身份"是 REGISTER_LOGIC 注册的字符串，完整清单来自 logics.json，
          手填任意名只会让运行时 channel_logic_get 查不到、通道空跑。详见
          docs/skills/rk3588-channel-logic/references/logic-naming-and-registration.md */}
      <F label="逻辑名称（从当前应用动态读取）">
        <select value={logic} disabled={catalogLoading || logicDefs.length === 0}
          onChange={e => selectLogic(e.target.value)}>
          <option value="">（未选择后处理逻辑）</option>
          {logicDefs.map(x => (
            <option key={x.name} value={x.name}>{x.label ? `${x.label}（${x.name}）` : x.name}</option>
          ))}
          {logic && !names.includes(logic) && (
            <option value={logic}>{logic}（⚠ 不在当前应用清单，请重新选择）</option>
          )}
        </select>
      </F>

      {catalogLoading && <div className="ncp-hint">正在读取当前应用的逻辑清单…</div>}
      {!catalogLoading && (catalogError || syncError) && (
        <div className="ncp-hint">⚠ 逻辑清单不可用：{catalogError || syncError}</div>
      )}
      {!catalogLoading && !catalogError && logicDefs.length === 0 && (
        <div className="ncp-hint">⚠ 当前应用没有声明任何通道逻辑。</div>
      )}
      {/* 动态渲染该 logic 的可调参数（来自 logics.json） */}
      <LogicParameterFields node={node} params={params} onUpdate={onUpdate} />

    </div>
  )
}

function LogicParameterFields({ node, params, onUpdate }: {
  node: Node
  params: LogicParam[]
  onUpdate: Props['onUpdate']
}) {
  const data = node.data as Record<string, unknown>
  const moduleParameters = data.logic_parameters && typeof data.logic_parameters === 'object' &&
    !Array.isArray(data.logic_parameters)
    ? data.logic_parameters as Record<string, unknown> : {}

  const valueOf = (param: LogicParam): unknown => moduleParameters[param.key]
  const setParam = (param: LogicParam, value: unknown) => {
    onUpdate(node.id, {
      logic_parameters: { ...moduleParameters, [param.key]: value },
    })
  }

  return <>
    {params.map(param => (
      <ParamField
        key={param.key}
        param={param}
        value={valueOf(param)}
        onChange={value => setParam(param, value)}
      />
    ))}
  </>
}

// 按参数类型动态渲染一个表单控件（int/float/string/bool/enum/text）
function ParamField({ param, value, onChange }: {
  param: LogicParam
  value: unknown
  onChange: (v: unknown) => void
}) {
  const label = `${param.label ?? param.key}${param.unit ? `（${param.unit}）` : ''}`
  const reloadHint = param.hot_reload === 'restart_required'
    ? '修改后需要重启程序。'
    : param.hot_reload === 'reset_state'
      ? '修改后会清空当前通道的逻辑状态。' : ''
  const hintText = [param.help, reloadHint].filter(Boolean).join(' ')
  const hint  = hintText ? <div className="ncp-hint">{hintText}</div> : null

  if (param.type === 'bool') {
    return (
      <label className="node-toggle">
        <input type="checkbox"
          checked={value !== undefined ? !!value : !!param.default}
          onChange={e => onChange(e.target.checked)} />
        {label}
      </label>
    )
  }
  if (param.type === 'enum') {
    return (
      <F label={label}>
        <select value={value !== undefined ? String(value) : String(param.default ?? '')}
          onChange={e => onChange(e.target.value)}>
          {(param.options ?? []).map(o => <option key={o} value={o}>{param.key === 'alarm_mode'
            ? ({ bare_head: '检测到未戴帽头部才告警', missing_helmet: '裸头优先 + 人员宽高过滤' } as Record<string, string>)[o] ?? o
            : o}</option>)}
        </select>
        {hint}
      </F>
    )
  }
  if (param.type === 'json') {
    return <JsonParamField param={param} value={value} onChange={onChange} label={label} hint={hint} />
  }
  if (param.type === 'text') {
    return (
      <F label={label}>
        <textarea rows={4} style={{ resize: 'vertical' }}
          value={value !== undefined ? String(value) : String(param.default ?? '')}
          placeholder={param.placeholder}
          onChange={e => onChange(e.target.value)} />
        {hint}
      </F>
    )
  }
  if (param.type === 'int' || param.type === 'float') {
    return (
      <F label={label}>
        <NumberField
          value={value ?? param.default}
          def={param.default !== undefined ? Number(param.default) : undefined}
          min={param.min} max={param.max}
          step={param.step ?? (param.type === 'float' ? 0.01 : 1)}
          integerOnly={param.type === 'int'}
          onChange={v => onChange(v)} />
        {hint}
      </F>
    )
  }
  // string
  return (
    <F label={label}>
      <input
        value={value !== undefined ? String(value) : String(param.default ?? '')}
        placeholder={param.placeholder}
        onChange={e => onChange(e.target.value)} />
      {hint}
    </F>
  )
}

function JsonParamField({ param, value, onChange, label, hint }: {
  param: LogicParam
  value: unknown
  onChange: (v: unknown) => void
  label: string
  hint: ReactNode
}) {
  const render = (input: unknown) => JSON.stringify(input ?? param.default ?? null, null, 2)
  const [text, setText] = useState(render(value))
  const [invalid, setInvalid] = useState(false)
  useEffect(() => setText(render(value)), [value]) // eslint-disable-line react-hooks/exhaustive-deps

  return (
    <F label={label}>
      <textarea rows={5} style={{ resize: 'vertical' }} value={text}
        onChange={event => {
          const next = event.target.value
          setText(next)
          try {
            const parsed = JSON.parse(next)
            const matchesContainer = param.json_type === 'array'
              ? Array.isArray(parsed)
              : param.json_type === 'object'
                ? parsed !== null && typeof parsed === 'object' && !Array.isArray(parsed)
                : true
            if (!matchesContainer) {
              setInvalid(true)
              return
            }
            setInvalid(false)
            onChange(parsed)
          } catch {
            setInvalid(true)
          }
        }} />
      {invalid && <div className="ncp-hint" style={{ color: '#ef4444' }}>
        JSON 格式不完整或容器类型不符，尚未保存该输入。
      </div>}
      {hint}
    </F>
  )
}

// Report form is implemented in ReportForm.tsx.

// ─────────────────────────────────────────────────────────────────────────────
// ROI info — 一个 ROI 节点连接一个视频流通道，可包含多个命名区域。
// ─────────────────────────────────────────────────────────────────────────────
function ROIInfo({ node }: { node: Node }) {
  const zones = useROIStore(s => s.zones[node.id] ?? EMPTY_ZONES)
  const n     = zones.length

  return (
    <div className="ncp-form">
      <div className={`ncp-roi-status ${n > 0 ? 'active' : ''}`}>
        {n > 0 ? `✔ 已配置 ${n} 个业务 ROI` : '🔲 尚未绘制业务 ROI'}
      </div>
      {n > 0 && (
        <ul className="ncp-roi-zone-ul">
          {zones.map((z, i) => (
            <li key={i}>{i + 1}. {z.name?.trim() || `区域${i + 1}`}（{z.polygon.length} 顶点）</li>
          ))}
        </ul>
      )}
    </div>
  )
}
