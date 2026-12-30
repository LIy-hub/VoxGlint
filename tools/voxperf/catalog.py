"""Source-derived inventory. Associations are candidates, never inferred savings."""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
JAVA = ROOT / 'fabric-bridge/src/main/java/dev/minecraftue/bridge'
UE = ROOT / 'ue-renderer/Source/MinecraftUEViewer/Private'


def loom_instance(version, bridge=ROOT / 'fabric-bridge'):
    """Match the default target and the runDir layout in fabric-bridge/gradle/target.gradle."""
    if version == 'default':
        properties = (bridge / 'gradle.properties').read_text(encoding='utf-8-sig')
        match = re.search(r'(?m)^[ \t]*minecraft_version[ \t]*=[ \t]*(\S+)[ \t]*\r?$', properties)
        if not match:
            raise ValueError('Missing minecraft_version in fabric-bridge/gradle.properties')
        version = match[1]
    if not re.fullmatch(r'\d+\.\d+(?:\.\d+)?', version) or not (bridge / 'targets' / version / 'gradle.properties').is_file():
        raise ValueError(f'Unsupported Minecraft target: {version}')
    return version, bridge / ('run' if version == '26.2' else f'run-mc{version}')


GROUPS = [
    ('world', '启动、进世界与资源', 'load|atlas|cache|shader|pso|resource|texture|pack|boot|milestone|init', 'BridgeViewer.cpp',
     '进程启动 握手 存档IO 解压反序列化 资源包解析 纹理图集 材质加载 Shader/PSO编译 首次上传 首帧可见 覆盖达标 进入稳态'),
    ('fabric', 'Minecraft 与 Fabric', 'fabric|chunk|minecraft|block|entity|particle|tick|terrain|hud|jvm|gc|vxg1', 'WorldBridge.java',
     '客户端Tick 区块读取生成 光照更新 脏区段 方块编辑 邻居失效 网格构建 VXG1体素采集 实体粒子HUD JVM_GC暂停 工作队列'),
    ('bridge', '桥接与 UE 接收', 'control|bridge|receive|near|transport|upload|camera|ui|outbound|shm|lease|fence', 'LocalTransport.java',
     '序列化 压缩 复制 共享内存租约 排队反压 传输 校验解码 合并 过期丢弃 提交 资源创建 上传 Fence完成 首次绘制'),
    ('lod', '地形与 LOD', 'terrain|distance|region|lod|clipmap|voxy|distant|mesh|chunk|near|coverage', 'BridgeOfflineClipmap.cpp',
     '近景区段 区域重建 内建Clipmap Voxy DistantHorizons 选层请求 缓存命中 解码建网 材质等待 遮罩接缝 驻留上传 剔除绘制 回收 光照LOD'),
    ('base', '几何与材质 (PBR)', 'base|visib|pbr|prepass|depth|gbuffer|rough|material|atlas|transluc|veloc|hzb|entit|normal|pom|occlu|texture|gpuscene', 'BridgeViewer.cpp',
     '场景更新 可见性剔除 DepthPrePass HZB BasePass GBuffer 速度缓冲 透明 动态实体 原版与LabPBR 图集补丁 法线粗糙金属AO 自发光湿润 浮雕POM'),
    ('light', '直射光、彩色光、阴影', 'light|shadow|vsm|csm|glass|sun|mega|emitter|raster|color|deferred|floodfill', 'BridgeEnvironment.cpp',
     '日月天光 方块灯 手持光 岩浆 灯光筛选预算 延迟光照 MegaLights 玻璃直射透色 DDA射线染色 CSM VSM 光追阴影 页分配失效 深度投影过滤'),
    ('voxel', '体素 DDA', 'dda|voxel|probe|radian|ray|trac|specular|denois|mcvoxel|minecraftvoxel', 'BridgeVoxelLighting.cpp',
     '区段解码 滚动页与页表 增量上传 探针辐照度 漫反射镜面追踪 命中着色 遮挡透射 历史拒绝 时域累积 空间滤波 上采样 合成'),
    ('gi', '软件 Lumen、反射及其他后端', 'lumen|reflect|tracing|gi|radiosity|ssr|ray|sdf|distancefield|hardware|blas|tlas|ssilvb', 'BridgeQuality.cpp',
     '地形代理 距离场 场景更新 SurfaceCache CardCapture RadianceCache ScreenProbeGather 屏幕追踪 软件追踪 去噪合成 不透明半透明水面反射 BLAS/TLAS'),
    ('sky', '天空、云、雾和天气', 'sky|atmo|cloud|fog|weather|rain|climate|wind|environment|wet|precip|snow|nether|endflash|cirrus', 'BridgeEnvironment.cpp',
     '天空大气LUT 区域天气 天气图 主云与局部云 密度采样 视线步进 光照采样 云影 SkyAO 时域重建合成 体积雾网格 介质注光 散射积分 降水 下界末地'),
    ('water', '水体与其他流体', 'water|fluid|wave|foam|caustic|lava|refract|puddle|slw|singlelayerwater', 'BridgeWaterBoundaryTint.cpp',
     '水网格 SingleLayerWater 水面反射折射 P2空气与折射阴影 焦散 水下雾 波浪 泡沫 流动岩浆'),
    ('post', '后处理与呈现', 'post|bloom|tone|aa|tsr|upscal|render|exposure|frame|draw|rhi|rt_|rtspan|sync|hud|sharp|blur|vignette|vsync|limit|present|swap|metalfx|fsr|eng\\.', 'BridgeViewportClient.cpp',
     '曝光 Bloom 色调映射 景深 运动模糊 AA TSR超分 UI合成 帧生成 交换链 Present 限帧 VSync等待'),
]

LABELS = {
    'control': '输入与控制',
    'receive': '桥接接收',
    'atlas': '图集轮询',
    'limit': '更新限帧',
    'ui': '界面上传与轮询',
    'nearPlan': '近景调度',
    'nearUpload': '近景区段上传',
    'nearFinish': '近景收尾与选择',
    'camera': '相机发布',
    'environment': '环境与天气更新',
    'clipmap': '远景 Clipmap 更新',
    'clipPersist': '远景持久化',
    'clipMaterial': '远景材质查询',
    'clipExternal': '外部远景',
    'clipAtlas': '远景环0图集',
    'clipStream': '远景流送',
    'status': '场景状态和手持光',
    'entities': '动态网格',
    'emitters': '灯与信标',
    'light': '点光和光照 LOD',
    'light_lava': '岩浆光照与喷发更新',
    'light_lumen_proxy': 'Lumen 地形代理更新 (GT)',
    'light_voxel': '体素 DDA 帧准备 (GT)',
    'light_select': '近景方块光源筛选 (GT)',
    'ue_gc': 'UE 垃圾回收 (GC 暂停)',
    'gt_post_tick': 'UE 引擎 GT 内部 (EndOfFrame/组件/GC)',
    'rt_scene_proxy': 'RT 场景代理与区段上传',
    'rt_cull_setup': 'RT 可见性剔除与阴影准备',
    'rt_basepass': 'RT BasePass 绘制命令构建',
    'rt_lighting': 'RT 光照与云雾 RDG 构建',
    'rt_post': 'RT 后处理 RDG 构建',
    'rt_rdg_exec': 'RT RDG 执行与队列提交/背压',
    'glass': '玻璃光照',
    'raster': '光栅管线更新',
    'outbound': '出口与诊断',
    'draw': '视口绘制提交',
    'rt_wait': '等待渲染线程栅栏',
    'rtSpan': '渲染线程标记跨度',
    'gpuSetup': 'GPU 准备跨度',
    'gpuBase': 'GPU 基础通道跨度',
    'gpuLight': 'GPU 光照与效果跨度',
    'gpuPost': 'GPU 后处理跨度',
    'fx.shadow': '阴影 (汇总)',
    'fx.lumen': 'Lumen (汇总)',
    'fx.mega': 'MegaLights (汇总)',
    'fx.cloudFog': '云和雾 (共用)',
    'fx.waterTrans': '水和透明 (共用)',
    'fx.sky': '天空 (汇总)',
    'fx.other': '光照未归类差额',
    'eng.game': '游戏线程忙碌 (CPU · GT)',
    'eng.gtWait': 'GT 帧尾同步等待',
    'eng.render': '渲染线程忙碌 (CPU · RT)',
    'eng.rhi': 'RHI 线程忙碌 (CPU · RHI)',
    'eng.present': 'SwapBuffer / Present',
    'eng.gpuFrame': 'GPU 总帧时 (引擎计数器)',
    'clipPersist': 'Clipmap 持久化',
    'clipMaterial': 'Clipmap 材质准备',
    'clipExternal': '外部 LOD 接收',
    'clipAtlas': 'Clipmap 图集更新',
    'clipStream': 'Clipmap 流送提交',
    'fabricTick': '客户端桥接 Tick',
    'terrain': '地形流',
    'effects': '场景特效',
    'waterGrid': '水网格采集',
    'precipitation': '降水采集',
    'lightning': '闪电采集',
    'beacons': '信标采集',
}

PASS_LABELS = {
    'Prepass': '深度预通道 (Prepass)',
    'HZB': '层级深度缓冲 (HZB)',
    'Basepass': '基础几何与材质 (BasePass)',
    'RenderVelocities': '运动速度缓冲',
    'GPUSceneUpdate': 'GPU 场景更新',
    'VisibilityCommands': '可见性剔除命令',
    'ShadowDepths': '阴影深度绘制',
    'Shadow Depths': '阴影深度绘制',
    'ShadowProjection': '阴影投影',
    'Shadow Projection': '阴影投影',
    'RenderDeferredLighting': '延迟光照',
    'Lights': '灯光着色',
    'LightGrid': '灯光网格剔除',
    'MegaLights': 'MegaLights 光照',
    'MegaLightsFrontLayerTranslucency': 'MegaLights 前层透明',
    'LumenScreenProbeGather': 'Lumen 屏幕探针聚集',
    'LumenReflections': 'Lumen 反射',
    'LumenSceneLighting': 'Lumen 场景光照',
    'LumenSceneUpdate': 'Lumen 场景更新 (Surface Cache)',
    'GlobalDistanceFieldUpdate': '全局距离场更新',
    'ScreenSpaceReflections': '屏幕空间反射 (SSR)',
    'ReflectionEnvironment': '反射环境',
    'DistanceFields': '距离场更新',
    'VolumetricCloud': '体积云',
    'VolumetricCloudShadow': '体积云阴影',
    'VolCloudReconstruction': '体积云时域重建',
    'VolCloudComposeOverScene': '体积云合成',
    'VolumetricFog': '体积雾',
    'Fog': '高度雾 / 指数雾',
    'SkyAtmosphere': '天空大气',
    'SkyAtmosphereLUTs': '天空大气 LUT',
    'SingleLayerWater': '单层水体 (SLW)',
    'Translucency': '半透明渲染',
    'Translucent Lighting': '半透明光照',
    'Distortion': '折射与扭曲',
    'BuildRenderingCommandsDeferred': '延迟渲染命令构建',
    'Render Velocities': '运动速度缓冲',
    'BeginOcclusionTests': '遮挡查询开始',
    'CaptureConvolveSkyEnvMap': '天空环境贴图卷积',
    'LightFunctionAtlasGeneration': '灯光函数图集生成',
    'BridgeLightShafts': '光束遮挡 (LightShafts)',
    'Minecraft Water FFT': '水体 FFT 波浪',
    'Queue Total': 'GPU 图形队列总忙碌',
    'FrontLayerTranslucencyGBuffer': '前层透明 GBuffer',
    'Postprocessing': '后处理',
    'TemporalSuperResolution': 'TSR 时域超分',
    'MinecraftVoxelLighting': '体素 DDA 光照总通道',
    'MinecraftVoxelUpload': '体素 DDA 增量上传',
    'MinecraftVoxelIrradiance': '体素 DDA 探针辐照度',
    'MinecraftVoxelTrace': '体素 DDA 射线追踪',
    'MinecraftVoxelTemporal': '体素 DDA 时域累积',
    'MinecraftVoxelSpatial': '体素 DDA 空间滤波',
    'MinecraftVoxelComposite': '体素 DDA 合成',
    'McWaterFFT': '水体 FFT 波浪',
    'McWaterCaustics': '水体焦散',
    'McRasterFloodfill': '光栅体素泛光填充',
    'McRasterSsilvb': '光栅 SSILVB 间接光',
    'McRasterScreenShadows': '光栅屏幕阴影',
    'McRasterDeferredComposite': '光栅延迟合成',
    'McRasterHistoryDownsample': '光栅历史降采样',
}


def groups(text):
    return [g for g, _, pattern, *_ in GROUPS if re.search(pattern, text, re.I)] or ['other']


def loc(path, text, pos):
    return str(path.relative_to(ROOT)) + ':' + str(text.count('\n', 0, pos) + 1)


def friendly_label(key):
    if key in LABELS:
        return LABELS[key]
    if key.startswith(('gpuPass.', 'gpuWait.')):
        is_wait = key.startswith('gpuWait.')
        rest = key.split('.', 1)[1]
        # e.g. Graphics0_VolumetricCloud
        if '_' in rest:
            queue, pass_name = rest.split('_', 1)
        else:
            queue, pass_name = '', rest
        zh = PASS_LABELS.get(pass_name, pass_name)
        suffix = ' 等待' if is_wait else ''
        qtag = f' [{queue}]' if queue and queue != 'Graphics0' else ''
        return f'{zh}{suffix}{qtag}'
    if key.startswith('GPU/'):
        p = key[4:]
        return PASS_LABELS.get(p, key)
    return key


def coverage_kind(k, measured):
    if k not in measured:
        return '未触发'
    if k.startswith('gpuPass.'):
        return '直接计时 · GPU Pass'
    if k.startswith('gpuWait.'):
        return '直接计时 · GPU 等待'
    if k.startswith('gpu') or k == 'rtSpan':
        return '区间跨度'
    if k.startswith('fx.'):
        return '同标签分组'
    if k.startswith('eng.'):
        return '引擎计数器'
    return '直接计时'


def inventory(measured):
    cat = {}
    opts = {}
    lines = {}
    for group, name, _, file, features in GROUPS:
        for feature in features.split():
            cat[group + '.' + feature] = [feature, [group], file, '待独立证据 · 不均摊共享通道']
    for path in [*UE.glob('*.cpp'), JAVA / 'WorldBridge.java', JAVA / 'SceneCapture.java']:
        text = path.read_text(errors='replace')
        for m in re.finditer(r'(?:BridgeSessionPerf::Mark\(TEXT\(|SessionPerf\.span\()"([^"]+)"', text):
            lines[m[1]] = loc(path, text, m.start())
        for m in re.finditer(r'(?:RDG_EVENT_NAME|RDG_EVENT_SCOPE|TRACE_CPUPROFILER_EVENT_SCOPE|DECLARE_GPU_STAT_NAMED)\(([^\n;]{1,130})', text):
            label = (re.findall('"([^"]+)"', m[1]) or [m[1].split(')')[0]])[0]
            cat.setdefault('scope/' + label, [PASS_LABELS.get(label, label), groups(label), loc(path, text, m.start()), '源码作用域 · 未独立计时'])
        for m in re.finditer(r'TEXT\("((?:r|sg|mcue|t|mc)\.[\w.]+)"\)', text):
            opts.setdefault(m[1], [m[1], m[1], groups(m[1]), loc(path, text, m.start()), 'CVar 引用'])
    hud = UE / 'BridgePerformanceHud.cpp'
    sess = UE / 'BridgeSessionPerf.cpp'
    for k in sorted(set(LABELS) | set(measured)):
        src = lines.get(k)
        if k.startswith(('gpu', 'fx.')):
            src = str(hud.relative_to(ROOT))
        elif k.startswith('eng.'):
            src = str(sess.relative_to(ROOT))
        elif k in ('draw', 'rtSpan'):
            src = 'ue-renderer/Source/MinecraftUEViewer/Private/BridgeViewportClient.cpp'
        cat[k] = [
            friendly_label(k),
            groups(k + ' ' + ('lighting' if k.startswith('fx.') else '')),
            src or '自动发现事件 · 保留原名',
            coverage_kind(k, measured),
        ]
    p = JAVA / 'BridgeGraphicsSettings.java'
    if p.exists():
        s = p.read_text(errors='replace')
        for m in re.finditer(r'^\s*(\w+)\("([\w.]+)",\s*(?:"([^"]+)"|null),\s*([^\n]+)', s, re.M):
            opts[m[1]] = [m[2], m[3] or '', groups(m[2] + ' ' + str(m[3])), loc(p, s, m.start()), m[4][:90]]
    p = JAVA / 'VoxGlintOptionCatalog.java'
    if p.exists():
        s = p.read_text(errors='replace')
        for piece in re.finditer(r'list\.add\((\w+)\("([\w.-]+)"(.*?)(?=\n\s*list\.add\(|\n    \})', s, re.S):
            t = piece[3][:2000]
            refs = list(dict.fromkeys(re.findall(r'Setting\.(\w+)', t)))
            names = re.findall(r'"([^"\n]*[一-龥][^"\n]*)"', t)
            timing = re.findall(r'(?:ApplyTiming|Persistence)\.(\w+)', t)
            opts['ui/' + piece[2]] = [
                names[0] if names else piece[2],
                ','.join(opts.get(k, ['', k])[1] for k in refs),
                groups(piece[2] + ' ' + ' '.join(refs)),
                loc(p, s, piece.start()),
                ' '.join(timing + names[1:2])[:180],
            ]
    for p in [JAVA / 'FarTerrainSettings.java', JAVA / 'VoxGlintPresetPolicy.java', ROOT / 'Start-Bridge.ps1', ROOT / 'Start-Bridge-Mac.sh']:
        if not p.exists():
            continue
        s = p.read_text(errors='replace')
        for m in re.finditer(r'(?:\b(?:boolean|int|Source|Quality|LoadBudget|ExecutionPolicy) |[-$])((?:Vox|Bridge)\w+|[a-z]\w+)(?=[,)= \n])', s):
            if p.suffix != '.java' and not m[1].startswith(('Vox', 'Bridge')):
                continue
            opts[p.stem + '/' + m[1]] = [m[1], '', ['lod'] if 'Far' in p.name else groups(m[1]), loc(p, s, m.start()), p.name]
    return cat, opts, {g: name for g, name, *_ in GROUPS} | {'other': '待分类'}
