package dev.minecraftue.bridge;

import com.sun.jna.Platform;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.network.chat.Component;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.EnumSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.function.IntConsumer;
import java.util.function.IntFunction;
import java.util.function.IntSupplier;
import java.util.function.Supplier;

import static dev.minecraftue.bridge.BridgeGraphicsSettings.FOLLOW;
import static dev.minecraftue.bridge.BridgeGraphicsSettings.Setting;

/** Declarative catalog of all VoxGlint settings organized into player-friendly categories. */
final class VoxGlintOptionCatalog {

    enum Category {
        GENERAL("概览与显示", "General & Display", "总画质、超分辨率、动态帧率与基础显示"),
        DISTANT_TERRAIN("远景地形", "Distant Terrain", "单人存档地形、半径、画质与加载预算"),
        LIGHTING("光照与阴影", "Lighting & Shadows", "Lumen 全局光照、反射、阴影与方块点光源"),
        SKY("天空与天气", "Sky & Weather", "体积云、大气雾、雨雪积水与末地远景"),
        WATER("水体", "Water", "P1/P2/P3 水体物理光学、焦散、波浪与清澈度"),
        COLOR("色彩与后处理", "Color & Post", "曝光、洞穴保底亮度、调色、泛光与镜头效果"),
        MATERIALS("材质与表面", "Materials & Surface", "自动法线凹凸、无缝玻璃与纹理过滤"),
        PHOTO_ADVANCED("摄影与高级", "Photo & Advanced", "路径追踪摄影、监控浮窗、配置档案与专家微调");

        final String zh;
        final String en;
        final String zhSubtitle;

        Category(String zh, String en, String zhSubtitle) {
            this.zh = zh;
            this.en = en;
            this.zhSubtitle = zhSubtitle;
        }

        String title(boolean chinese) {
            return chinese ? zh : en;
        }
    }

    enum Impact {
        NONE("无损耗", "Negligible", 0xFF5CD68D),
        LOW("低开销", "Low", 0xFF5CC8E6),
        MEDIUM("中开销", "Medium", 0xFFF0C95A),
        HIGH("高开销", "High", 0xFFF08B49),
        EXTREME("极高开销", "Very High", 0xFFE65C5C);

        final String zh;
        final String en;
        final int color;

        Impact(String zh, String en, int color) {
            this.zh = zh;
            this.en = en;
            this.color = color;
        }

        String label(boolean chinese) {
            return chinese ? zh : en;
        }
    }

    enum ApplyTiming {
        INSTANT("实时生效", "Applies immediately"),
        RELOAD_WORLD("自动刷新区块", "Refreshes terrain automatically"),
        RELOAD_PACKS("退出时重载资源包", "Reloads resources on close"),
        RESTART_UE("重启渲染器生效", "Requires renderer restart");

        final String zh;
        final String en;

        ApplyTiming(String zh, String en) {
            this.zh = zh;
            this.en = en;
        }

        String label(boolean chinese) {
            return chinese ? zh : en;
        }
    }

    enum Persistence {
        PRESET_CONTROLLED("跟随总画质预设", "Reset when switching preset"),
        KEPT_ON_PRESET("切画质档保留", "Kept across preset switches"),
        VANILLA_SYNC("同步至 MC 设置", "Synced with Minecraft options"),
        ACTION("操作", "Action");

        final String zh;
        final String en;

        Persistence(String zh, String en) {
            this.zh = zh;
            this.en = en;
        }

        String label(boolean chinese) {
            return chinese ? zh : en;
        }
    }

    enum ControlKind {
        CYCLE,
        SLIDER,
        ACTION,
        FOLD_TOGGLE
    }

    interface Host {
        Minecraft minecraft();
        boolean chinese();
        BridgeQuality quality();
        void setQuality(BridgeQuality quality);
        BridgeGraphicsSettings graphics();
        BridgeSettings bridge();
        void setBridge(BridgeSettings bridge);
        Map<String, String> effective();
        boolean expertExpanded();
        void setExpertExpanded(boolean expanded);
        void saveQuality(BridgeQuality next);
        void saveGraphics(Map<Setting, Integer> updates);
        void saveBridge(BridgeSettings next);
        void saveFarTerrain(FarTerrainSettings next);
        void saveVanillaOptions();
        void notifyInfo(String zh, String en);
        void notifyError(String zh, String en, Throwable error);
        void startHdrCalibration();
        void closeForPhoto();
        void rebuildList();
    }

    static final class OptionEntry {
        final String id;
        final Category category;
        final String groupZh;
        final String groupEn;
        final String nameZh;
        final String nameEn;
        final String descZh;
        final String descEn;
        final String keywords;
        final Impact impact;
        final ApplyTiming timing;
        final Persistence persistence;
        final ControlKind kind;
        final boolean expertOnly;
        final boolean livePreview;
        final Set<Setting> backingSettings;
        final String effectiveKey;

        // Slider / cycle bindings
        final int min;
        final int max;
        final int step;
        final List<Integer> cycleValues;
        final IntSupplier getter;
        final IntConsumer setter;
        final IntFunction<String> formatter;
        final Supplier<Boolean> modifiedCheck;
        final Runnable resetter;
        final Supplier<String> disabledReason;
        final Supplier<String> reportedValue;
        final Runnable action;

        OptionEntry(String id, Category category, String groupZh, String groupEn,
                    String nameZh, String nameEn, String descZh, String descEn, String keywords,
                    Impact impact, ApplyTiming timing, Persistence persistence, ControlKind kind,
                    boolean expertOnly, boolean livePreview, Set<Setting> backingSettings, String effectiveKey,
                    int min, int max, int step, List<Integer> cycleValues,
                    IntSupplier getter, IntConsumer setter, IntFunction<String> formatter,
                    Supplier<Boolean> modifiedCheck, Runnable resetter,
                    Supplier<String> disabledReason, Supplier<String> reportedValue, Runnable action) {
            this.id = id;
            this.category = category;
            this.groupZh = groupZh;
            this.groupEn = groupEn;
            this.nameZh = nameZh;
            this.nameEn = nameEn;
            this.descZh = descZh;
            this.descEn = descEn;
            this.keywords = keywords.toLowerCase(Locale.ROOT);
            this.impact = impact;
            this.timing = timing;
            this.persistence = persistence;
            this.kind = kind;
            this.expertOnly = expertOnly;
            this.livePreview = livePreview;
            this.backingSettings = backingSettings;
            this.effectiveKey = effectiveKey;
            this.min = min;
            this.max = max;
            this.step = step;
            this.cycleValues = cycleValues;
            this.getter = getter;
            this.setter = setter;
            this.formatter = formatter;
            this.modifiedCheck = modifiedCheck;
            this.resetter = resetter;
            this.disabledReason = disabledReason;
            this.reportedValue = reportedValue;
            this.action = action;
        }

        String name(boolean zh) { return zh ? nameZh : nameEn; }
        String desc(boolean zh) { return zh ? descZh : descEn; }
        String group(boolean zh) { return zh ? groupZh : groupEn; }

        String disabledReason() { return disabledReason.get(); }

        List<Integer> selectableValues(Host host) {
            if (backingSettings.contains(Setting.HARDWARE_LIGHTING)) {
                if (!isRayTracingUnavailable(host)) return cycleValues;
                List<Integer> fallback = new ArrayList<>(cycleValues.size());
                for (int value : cycleValues) {
                    if (value != 1) fallback.add(value);
                }
                return fallback;
            }
            if (backingSettings.contains(Setting.WINDOW_RESIZE_REQUEST)) {
                return availableWindowPresets(host);
            }
            if (!backingSettings.contains(Setting.FRAME_GEN_MULTIPLIER)) return cycleValues;
            int mask = effectiveInt(host, "FrameGenModes", 0);
            List<Integer> supported = new ArrayList<>(cycleValues);
            for (int mode = 2; mode <= Setting.FRAME_GEN_MULTIPLIER.max; mode++) {
                if ((mask & (1 << mode)) != 0) supported.add(mode);
            }
            return supported;
        }

        boolean matchesSearch(String queryLower) {
            if (queryLower.isEmpty()) return true;
            return nameZh.toLowerCase(Locale.ROOT).contains(queryLower)
                    || nameEn.toLowerCase(Locale.ROOT).contains(queryLower)
                    || groupZh.toLowerCase(Locale.ROOT).contains(queryLower)
                    || groupEn.toLowerCase(Locale.ROOT).contains(queryLower)
                    || descZh.toLowerCase(Locale.ROOT).contains(queryLower)
                    || descEn.toLowerCase(Locale.ROOT).contains(queryLower)
                    || keywords.contains(queryLower);
        }
    }

    private VoxGlintOptionCatalog() {}

    static List<OptionEntry> build(Host host) {
        List<OptionEntry> list = new ArrayList<>(64);
        var renderer = RenderModeController.INSTANCE;
        if (renderer.available()) {
            list.add(cycle("runtime_renderer", Category.GENERAL, "渲染器", "Renderer",
                    "VoxGlint 运行时开关", "VoxGlint renderer",
                    "在 UE 和 Minecraft 原生窗口之间切换。启动期间可再次点击或按 Esc 取消。",
                    "Switch between Unreal and the native Minecraft window. Click again or press Esc to cancel startup.",
                    "原版 开启 关闭 切换 vanilla toggle", Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET,
                    false, Set.of(), null, List.of(0, 1), () -> renderer.active() ? 1 : 0,
                    value -> renderer.toggle(), v -> renderer.busy() ? renderer.label(host.chinese()).getString() : onOff(host, v),
                    () -> false, () -> {},
                    () -> renderer.busy() ? renderer.label(host.chinese()).getString() : null, () -> null));
        }
        addGeneral(list, host);
        addDistantTerrain(list, host);
        addLighting(list, host);
        addSky(list, host);
        addWater(list, host);
        addColor(list, host);
        addMaterials(list, host);
        addPhotoAndAdvanced(list, host);
        return list;
    }

    private static void addDistantTerrain(List<OptionEntry> list, Host h) {
        Category category = Category.DISTANT_TERRAIN;
        String streamingZh = "显示与加载", streamingEn = "Visibility & Streaming";
        String detailZh = "远景画质", detailEn = "Distant Terrain Quality";
        Supplier<FarTerrainSettings> settings = FarTerrainSettings::current;
        FarTerrainSettings defaults = FarTerrainSettings.DEFAULT;
        Supplier<String> memoryWarning = () -> settings.get().hasLargeHighDetailLayout()
                ? txt(h, "高精度大半径启用内存限流，达到预算时会降低实际精度或半径。",
                        "Large high-detail layouts use memory limits and may stream at lower detail or radius.")
                : null;
        Supplier<String> requiresCustom = () -> settings.get().quality() == FarTerrainSettings.Quality.CUSTOM
                ? null : txt(h, "选择自定义画质后可调整", "Select Custom quality to adjust");
        IntFunction<String> chunks = v -> v + txt(h, " 区块", " chunks");
        list.add(cycle("distant_terrain", category, streamingZh, streamingEn,
                "远景地形", "Distant Terrain",
                "显示所选来源提供的远景地形。关闭后释放远景瓦片。",
                "Shows distant terrain from the selected source. Turning this off releases distant tiles.",
                "clipmap terrain 远景 地形 存档", Impact.HIGH, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET,
                false, Set.of(), null, List.of(0, 1), () -> settings.get().enabled() ? 1 : 0,
                v -> h.saveFarTerrain(settings.get().withEnabled(v != 0)), v -> onOff(h, v),
                () -> settings.get().enabled() != defaults.enabled(),
                () -> h.saveFarTerrain(settings.get().withEnabled(defaults.enabled())), () -> null, () -> null));

        list.add(cycle("distant_source", category, streamingZh, streamingEn,
                "远景数据来源", "Distant Terrain Source",
                "自动依次使用 Voxy、Distant Horizons 和内置远景。手动选择的模组不可用时使用内置远景。",
                "Auto selects Voxy first, then Distant Horizons, then built-in terrain. Unavailable manual selections use built-in terrain.",
                "clipmap voxy distant horizons dh source 数据 来源 远景", Impact.MEDIUM, ApplyTiming.INSTANT,
                Persistence.KEPT_ON_PRESET, false, Set.of(), null, List.of(0, 1, 2, 3),
                () -> settings.get().source().ordinal(),
                v -> h.saveFarTerrain(settings.get().withSource(FarTerrainSettings.Source.values()[v])),
                v -> switch (FarTerrainSettings.Source.values()[v]) {
                    case AUTO -> txt(h, "自动", "Auto");
                    case BUILTIN -> txt(h, "内置", "Built-in");
                    case VOXY -> "Voxy";
                    case DH -> "Distant Horizons";
                }, () -> settings.get().source() != defaults.source(),
                () -> h.saveFarTerrain(settings.get().withSource(defaults.source())), () -> null,
                () -> ExternalLodStream.optionNotice(settings.get().source(), h.chinese())));

        list.add(cycle("distant_auto_load", category, streamingZh, streamingEn,
                "自动加载单人存档", "Auto-load Singleplayer Saves",
                "从存档读取已探索的远景地形。生成未探索区块需要单独开启。",
                "Reads explored terrain from disk. Generation of new chunks requires a separate opt-in.",
                "clipmap auto load 单人 存档", Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET,
                false, Set.of(), null, List.of(0, 1), () -> settings.get().autoLoad() ? 1 : 0,
                v -> h.saveFarTerrain(settings.get().withAutoLoad(v != 0)), v -> onOff(h, v),
                () -> settings.get().autoLoad() != defaults.autoLoad(),
                () -> h.saveFarTerrain(settings.get().withAutoLoad(defaults.autoLoad())), () -> null, () -> null));

        list.add(cycle("distant_generate_unexplored", category, streamingZh, streamingEn,
                "生成未探索地形", "Generate Unexplored Chunks",
                "允许内置远景在单人主世界后台生成新区块并写入存档。影响本实例的单人世界，可能增加存档大小。关闭后停止新请求，已生成的区块保留。",
                "Allows built-in terrain to generate new chunks in singleplayer Overworld saves in this instance. Saves may grow. Disabling stops new requests and keeps existing chunks.",
                "pregen 预生成 新区块 存档", Impact.HIGH, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET,
                false, Set.of(), null, List.of(0, 1), () -> settings.get().generateUnexplored() ? 1 : 0,
                v -> h.saveFarTerrain(settings.get().withGeneration(v != 0)), v -> onOff(h, v),
                () -> settings.get().generateUnexplored(), () -> h.saveFarTerrain(settings.get().withGeneration(false)),
                () -> null, () -> {
                    if (!settings.get().generateUnexplored()) return null;
                    if (!settings.get().allowsGeneration() || IntegratedChunkPreloader.maxRadius() == 0)
                        return txt(h, "已暂停，请检查远景、自动加载和启动参数。", "Paused. Check terrain, auto-load and launch options.");
                    int radius = Math.min(IntegratedChunkPreloader.maxRadius(), settings.get().radius());
                    return txt(h, "预生成半径上限 " + radius + " 区块。", "Generation radius limit " + radius + " chunks.");
                }));

        list.add(cycle("distant_cache_multiplayer", category, streamingZh, streamingEn,
                "记录联机地形", "Cache Multiplayer Terrain",
                "使用 VoxGlint 远景时，将服务器已发送的地形保存到本机 voxglint-farcache。关闭后保留已有文件。启用时用 /voxglint farcache clear 清除当前服务器缓存。",
                "Stores terrain received from servers in voxglint-farcache while VoxGlint distant terrain is active. Disabling keeps files. Use /voxglint farcache clear while active to clear this server.",
                "multiplayer cache 联机 缓存", Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET,
                false, Set.of(), null, List.of(0, 1), () -> settings.get().cacheMultiplayer() ? 1 : 0,
                v -> h.saveFarTerrain(settings.get().withMultiplayerCache(v != 0)), v -> onOff(h, v),
                () -> settings.get().cacheMultiplayer(), () -> h.saveFarTerrain(settings.get().withMultiplayerCache(false)),
                () -> null, () -> {
                    if (!RemoteChunkCache.permitted()) return txt(h, "启动参数已停用缓存。", "Disabled by launch options.");
                    if (!settings.get().cacheMultiplayer()) return null;
                    var cache = WorldBridge.INSTANCE.remoteCacheStats();
                    if (!cache.recording()) return txt(h, "未记录联机地形。", "Recording inactive.");
                    long mib = cache.estimatedDiskBytes() >> 20;
                    return txt(h, "缓存目录估算占用 " + mib + " MiB", "Estimated cache usage " + mib + " MiB");
                }));

        list.add(slider("distant_radius", category, streamingZh, streamingEn,
                "远景半径", "Distant Terrain Radius",
                "设置以相机为中心的远景半径。地形从有效半径的 78% 开始淡出。",
                "Sets the distant terrain radius around the camera. Terrain begins fading at 78% of this radius.",
                "clipmap radius distance 远景 半径 视距", Impact.HIGH, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET,
                false, false, Set.of(), null, FarTerrainSettings.MIN_RADIUS, FarTerrainSettings.MAX_RADIUS,
                FarTerrainSettings.RADIUS_STEP, () -> settings.get().radius(),
                v -> h.saveFarTerrain(settings.get().withRadius(v)), chunks, () -> settings.get().radius() != defaults.radius(),
                () -> h.saveFarTerrain(settings.get().withRadius(defaults.radius())), () -> null, memoryWarning));

        list.add(cycle("distant_radius_quick", category, streamingZh, streamingEn,
                "快捷半径", "Quick Radius",
                "在 64、128、256、512 区块之间快捷切换。",
                "Quickly select 64, 128, 256, or 512 chunks.",
                "clipmap radius preset 64 128 256 512 半径 快捷", Impact.HIGH, ApplyTiming.INSTANT,
                Persistence.KEPT_ON_PRESET, false, Set.of(), null, List.of(64, 128, 256, 512),
                () -> settings.get().radius(), v -> h.saveFarTerrain(settings.get().withRadius(v)), chunks,
                () -> settings.get().radius() != defaults.radius(),
                () -> h.saveFarTerrain(settings.get().withRadius(defaults.radius())), () -> null, memoryWarning));

        list.add(cycle("distant_load_budget", category, streamingZh, streamingEn,
                "加载负载", "Streaming Budget",
                "控制并行解析区域存档的线程数和每帧上传到显卡的地形量。",
                "Controls parallel region decoding and how much distant geometry can upload per frame.",
                "clipmap streaming budget low balanced fast 加载 并发 上传", Impact.MEDIUM, ApplyTiming.INSTANT,
                Persistence.KEPT_ON_PRESET, false, Set.of(), null, List.of(0, 1, 2),
                () -> settings.get().loadBudget().ordinal(),
                v -> h.saveFarTerrain(settings.get().withLoadBudget(FarTerrainSettings.LoadBudget.values()[v])),
                v -> switch (v) {
                    case 0 -> txt(h, "低负载", "Low");
                    case 2 -> txt(h, "快速", "Fast");
                    default -> txt(h, "均衡", "Balanced");
                }, () -> settings.get().loadBudget() != defaults.loadBudget(),
                () -> h.saveFarTerrain(settings.get().withLoadBudget(defaults.loadBudget())), () -> null, () -> null));

        list.add(cycle("distant_all_lod_textures", category, detailZh, detailEn,
                "全部 LOD 真实贴图", "All-LOD Real Textures",
                "开启后所有远景 LOD 层级都使用原版方块贴图（实时生效，方便直接对比帧率）；关闭时仅最内圈使用贴图。",
                "Use vanilla block textures across all distant LOD rings (instant toggle for FPS comparison). When off, only the innermost Ring 0 uses textures.",
                "clipmap lod texture 贴图 纹理 真实贴图 远景", Impact.MEDIUM, ApplyTiming.INSTANT,
                Persistence.KEPT_ON_PRESET, false, Set.of(), null, List.of(0, 1),
                () -> settings.get().allLodTextures() ? 1 : 0,
                v -> h.saveFarTerrain(settings.get().withAllLodTextures(v != 0)), v -> onOff(h, v),
                () -> settings.get().allLodTextures() != defaults.allLodTextures(),
                () -> h.saveFarTerrain(settings.get().withAllLodTextures(defaults.allLodTextures())),
                () -> null, () -> null));

        list.add(cycle("distant_quality", category, detailZh, detailEn,
                "远景画质", "Distant Terrain Quality",
                "性能 0.75× / 16 格，均衡 1× / 16 格，高 1.5× / 8 格，极高 2× / 4 格。",
                "Performance 0.75× / 16 blocks, Balanced 1× / 16, High 1.5× / 8, and Ultra 2× / 4.",
                "clipmap quality performance balanced high ultra custom 远景 画质 自定义", Impact.HIGH,
                ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, Set.of(), null, List.of(0, 1, 2, 3, 4),
                () -> settings.get().quality().ordinal(),
                v -> h.saveFarTerrain(settings.get().withQuality(FarTerrainSettings.Quality.values()[v])),
                v -> switch (v) {
                    case 0 -> txt(h, "性能", "Performance");
                    case 2 -> txt(h, "高", "High");
                    case 3 -> txt(h, "极高", "Ultra");
                    case 4 -> txt(h, "自定义", "Custom");
                    default -> txt(h, "均衡", "Balanced");
                }, () -> settings.get().quality() != defaults.quality(),
                () -> h.saveFarTerrain(settings.get().withQuality(defaults.quality())), () -> null, memoryWarning));

        list.add(slider("distant_density", category, detailZh, detailEn,
                "自定义细节倍率", "Custom Detail Scale",
                "调整各级细节环的覆盖范围。倍率越高，精细地形延伸越远。",
                "Scales how far each finer level of detail extends from the camera.",
                "clipmap density detail scale 细节 倍率", Impact.HIGH, ApplyTiming.INSTANT,
                Persistence.KEPT_ON_PRESET, false, false, Set.of(), null,
                FarTerrainSettings.MIN_DENSITY, FarTerrainSettings.MAX_DENSITY, 1,
                () -> settings.get().customDensityPercent(), v -> h.saveFarTerrain(settings.get().withCustomDensityPercent(v)),
                v -> String.format(Locale.ROOT, "%.2f×", v / 100.0),
                () -> settings.get().customDensityPercent() != defaults.customDensityPercent(),
                () -> h.saveFarTerrain(settings.get().withCustomDensityPercent(defaults.customDensityPercent())),
                requiresCustom, memoryWarning));

        list.add(cycle("distant_max_voxel", category, detailZh, detailEn,
                "自定义最大体素", "Custom Maximum Voxel Size",
                "控制最远地形的体素尺寸。较小的体素能保留更细的形状。",
                "Sets the voxel size cap for far terrain. Smaller voxels retain finer shapes.",
                "clipmap max voxel 体素 精度", Impact.HIGH, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET,
                false, Set.of(), null, List.of(4, 8, 16), () -> settings.get().customMaxVoxelSize(),
                v -> h.saveFarTerrain(settings.get().withCustomMaxVoxelSize(v)), v -> v + txt(h, " 格", " blocks"),
                () -> settings.get().customMaxVoxelSize() != defaults.customMaxVoxelSize(),
                () -> h.saveFarTerrain(settings.get().withCustomMaxVoxelSize(defaults.customMaxVoxelSize())),
                requiresCustom, memoryWarning));
    }

    // -------------------------------------------------------------------------
    // 1. GENERAL & DISPLAY
    // -------------------------------------------------------------------------
    private static void addGeneral(List<OptionEntry> list, Host h) {
        if (RendererSetupScreen.available()) {
            list.add(action("renderer_setup", Category.GENERAL, "安装与运行", "Installation",
                    "管理 Windows 渲染器", "Manage Windows Renderer",
                    "安装或修复当前实例的 Windows 渲染器，查看启动状态。",
                    "Install or repair the renderer for this instance and check its startup status.",
                    "renderer install download repair 渲染器 安装 下载 修复",
                    Impact.NONE, ApplyTiming.INSTANT, Persistence.ACTION, false,
                    () -> McClient.setScreen(h.minecraft(), new RendererSetupScreen(McClient.screen(h.minecraft()))),
                    () -> null));
        }
        String g1Zh = "画质与光追", g1En = "Quality & Ray Tracing";
        list.add(cycle("quality_preset", Category.GENERAL, g1Zh, g1En,
                "总画质预设", "Quality Preset",
                Platform.isMac()
                        ? "手动选择性能档时，默认以原生分辨率光栅化，保留电影级阴影和水体，区域体积云默认自适应采样。自动模式按显存预算选档。切档会清除画质和专家覆盖项，保留个人偏好。"
                        : "自动按启动时的光追支持和显存预算选择性能、均衡或高。也可手动选择六档画质，包括纯光栅高。切换档位会清除画质和专家覆盖项，保留个人偏好。",
                Platform.isMac()
                        ? "Selecting Performance uses native-resolution rasterization with Cinematic shadows and water. Regional volumetric clouds use adaptive sampling by default. Auto follows the VRAM budget. Switching clears quality and expert overrides and keeps personal preferences."
                        : "Auto chooses Performance, Balanced, or High from ray-tracing support and the startup VRAM budget. You can also select a preset directly. Switching clears quality and expert overrides while keeping personal preferences.",
                "preset quality tier auto performance rasterhigh raster balanced high ultra cinematic 2K RTX 3060 自动 性能 纯光栅高 均衡 高 极高 电影级 画质 预设",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false, Set.of(), null,
                List.of(6, 0, 5, 1, 2, 3, 4),
                () -> presetIndex(h.quality()),
                v -> h.saveQuality(presetFromIndex(v)),
                v -> {
                    String base = qualityName(presetFromIndex(v), h.chinese());
                    if (h.graphics().hasQualityOrExpertOverrides()) {
                        return h.chinese() ? "自定义（基于 " + base + "）" : "Custom (" + base + ")";
                    }
                    return base;
                },
                () -> h.quality() != BridgeQuality.Startup || h.graphics().hasQualityOrExpertOverrides(),
                () -> h.saveQuality(BridgeQuality.Startup),
                () -> null,
                () -> reportEffectiveQuality(h)));

        list.add(cycle("hardware_rt", Category.GENERAL, g1Zh, g1En,
                "渲染模式（硬件光追 / 软件光追 / 光栅）", "Rendering Path (Hardware RT / Software RT / Raster)",
                "硬件光追使用 Lumen。软件光追默认使用软件 Lumen，可在「光照与阴影」中改用体素 DDA。光栅模式使用 SSR、阴影贴图和 Minecraft 原版光照。",
                "Hardware RT uses Lumen. Software RT defaults to software Lumen. Select voxel DDA under Lighting & Shadows to switch. Raster uses SSR, shadow maps and Minecraft lighting.",
                "hwrt swrt raytracing lumen raster 光追 硬件 软件 光栅 兼容 回退 渲染路径",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HARDWARE_LIGHTING), Setting.HARDWARE_LIGHTING.effectiveKey,
                List.of(FOLLOW, 1, 2, 0),
                () -> h.graphics().get(Setting.HARDWARE_LIGHTING),
                v -> h.saveGraphics(Map.of(Setting.HARDWARE_LIGHTING, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 1 -> txt(h, "硬件光追 (Lumen)", "Hardware RT (Lumen)");
                    case 2 -> txt(h, "软件光追", "Software RT");
                    default -> txt(h, "光栅化 (SSR)", "Raster (SSR)");
                },
                () -> h.graphics().isOverridden(Setting.HARDWARE_LIGHTING),
                () -> h.saveGraphics(Map.of(Setting.HARDWARE_LIGHTING, FOLLOW)),
                () -> null,
                () -> reportHwrt(h)));

        list.add(cycle("startup_disable_rt", Category.GENERAL, g1Zh, g1En,
                "启动时禁用硬件光追", "Disable Hardware RT at Launch",
                "下次启动时使用 -noraytracing，跳过地形光追加速结构（BLAS）构建以节省显存和 CPU。仍可选择体素 DDA、设备支持的软件 Lumen 或光栅化。",
                "Launch with -noraytracing to skip terrain BLAS builds and save VRAM and CPU time. Voxel DDA, supported software Lumen and rasterization remain available after restart.",
                "noraytracing hardware blas launch 光栅 禁用硬件光追 重启 显存 软件 体素",
                Impact.HIGH, ApplyTiming.RESTART_UE, Persistence.KEPT_ON_PRESET, false,
                Set.of(), null, List.of(0, 1),
                () -> h.bridge().disableRayTracing() ? 1 : 0,
                v -> h.saveBridge(h.bridge().withDisableRayTracing(v == 1)),
                v -> v == 1 ? txt(h, "已启用（重启生效）", "Enabled (Restart)") : txt(h, "关闭（允许硬件光追）", "Off (Allow HWRT)"),
                () -> h.bridge().disableRayTracing(),
                () -> h.saveBridge(h.bridge().withDisableRayTracing(false)),
                () -> null,
                () -> {
                    String raw = h.effective().get("RayTracingAvailable");
                    if (raw == null) return null;
                    return "1".equals(raw) ? txt(h, "当前进程支持硬件光追", "Hardware RT available")
                            : txt(h, "当前进程不支持硬件光追", "Hardware RT unavailable");
                }));

        // Built-in quick hardware profile selector (action cycle)
        final int[] selectedBuiltin = {2};
        list.add(cycle("builtin_profile_pick", Category.GENERAL, g1Zh, g1En,
                "硬件优化模板", "Hardware Tuning Template",
                "按显卡等级快速匹配对应总画质档（兼容→性能、纯光栅高画质→纯光栅高、主流显卡→均衡、RTX 3060→高、中高端显卡→极高、电影级→电影级）。选择后点击下方按钮应用。",
                "Matches a recommended preset by GPU tier (Compatibility -> Performance, Pure Raster High -> Raster High, Mainstream -> Balanced, RTX 3060 -> High, Enthusiast -> Ultra, Cinematic -> Cinematic). Select and apply below.",
                "rtx 3060 4070 4090 profile preset template cinematic raster rasterhigh 显卡 模板 推荐 优化 电影级 纯光栅",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.ACTION, false, Set.of(), null,
                List.of(0, 5, 1, 2, 3, 4),
                () -> selectedBuiltin[0],
                v -> selectedBuiltin[0] = v,
                v -> {
                    var p = VoxGlintProfiles.BUILTINS.get(BridgeMath.clamp(v, 0, VoxGlintProfiles.BUILTINS.size() - 1));
                    return h.chinese() ? p.zhName() : p.enName();
                },
                () -> false, () -> {}, () -> null, () -> null));

        list.add(action("builtin_profile_apply", Category.GENERAL, g1Zh, g1En,
                "应用所选优化模板", "Apply Selected Template",
                "将上方选中的推荐硬件方案写入当前配置（保留你的亮度、调色、水体清澈度等个人偏好）。",
                "Applies the selected hardware tuning template while keeping your personal visual preferences.",
                "apply template profile 模板 应用 推荐",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.ACTION, false,
                () -> {
                    var p = VoxGlintProfiles.BUILTINS.get(BridgeMath.clamp(selectedBuiltin[0], 0, VoxGlintProfiles.BUILTINS.size() - 1));
                    try {
                        BridgeQuality q = VoxGlintProfiles.applyBuiltin(p, h.graphics());
                        h.setQuality(q);
                        h.notifyInfo("已应用模板：" + p.zhName(), "Applied template: " + p.enName());
                        h.rebuildList();
                    } catch (IOException e) {
                        h.notifyError("应用模板失败", "Failed to apply template", e);
                    }
                }, () -> null));

        String g2Zh = "清晰度与超分辨率", g2En = "Resolution & Anti-Aliasing";
        Supplier<String> engineResolutionOnly = () -> h.graphics().isOverridden(Setting.UPSCALER)
                ? txt(h, "当前由第三方超分控制", "Controlled by the selected upscaler") : null;
        Supplier<String> manualScaleDisabled = () -> {
            if (hasRenderResolutionTarget(h)) {
                return txt(h, "当前由 3D 渲染分辨率目标控制", "Controlled by 3D Target Render Resolution");
            }
            String reason = engineResolutionOnly.get();
            if (reason != null) return reason;
            return h.graphics().get(Setting.DYNAMIC_RES) == 1
                    ? txt(h, "动态分辨率已接管渲染比例", "Controlled by Dynamic Resolution") : null;
        };
        list.add(cycle("temporal_upscaler", Category.GENERAL, g2Zh, g2En,
                "超分算法", "Upscaler",
                "选择 UE 自带方案或 DLSS、FSR、XeSS。所选算法不可用时使用 TSR。",
                "Select the Unreal renderer, DLSS, FSR or XeSS. Unavailable choices fall back to TSR.",
                "upscaler dlss fsr xess tsr 超分 算法",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.UPSCALER), Setting.UPSCALER.effectiveKey, List.of(FOLLOW, 1, 2, 3),
                () -> h.graphics().get(Setting.UPSCALER), v -> h.saveGraphics(Map.of(Setting.UPSCALER, v)),
                v -> switch (v) {
                    case 1 -> "DLSS";
                    case 2 -> "FSR";
                    case 3 -> "XeSS";
                    default -> txt(h, "UE 自带", "Unreal");
                },
                () -> h.graphics().isOverridden(Setting.UPSCALER),
                () -> h.saveGraphics(Map.of(Setting.UPSCALER, FOLLOW)),
                () -> null, () -> "1".equals(h.effective().get("UpscalerFallback"))
                        ? txt(h, "所选超分不可用，正在使用 TSR", "Selected upscaler unavailable. Using TSR.")
                        : h.effective().get("RenderedUpscaler")));

        list.add(cycle("render_resolution", Category.GENERAL, g2Zh, g2En,
                "3D 渲染分辨率目标", "3D Target Render Resolution",
                "按目标纵向分辨率（720p–2160p）锁定 3D 内部渲染高度，自动保持当前窗口/带鱼屏宽高比，调整窗口尺寸时自动重算，且不影响 Minecraft UI 清晰度。TSR 支持最高 150% 超采样，DLSS/FSR/XeSS 按算法范围自动钳制至原生 100%。",
                "Locks internal 3D render height (720p-2160p) while preserving window aspect ratio and crisp Minecraft UI. Automatically recomputes on window resize; TSR supports up to 150% supersampling while DLSS/FSR/XeSS clamp up to 100%.",
                "render resolution target 720p 900p 1080p 1440p 2k 4k 2160p scale 分辨率 渲染分辨率 清晰度",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.RENDER_RESOLUTION), Setting.RENDER_RESOLUTION.effectiveKey,
                List.of(FOLLOW, 720, 900, 1080, 1440, 2160),
                () -> {
                    int v = h.graphics().get(Setting.RENDER_RESOLUTION);
                    return v <= 0 ? FOLLOW : v;
                },
                v -> h.saveGraphics(Map.of(Setting.RENDER_RESOLUTION, v)),
                v -> switch (v) {
                    case FOLLOW, 0 -> txt(h, "按比例 / 超分档位", "By Scale / Upscaler Mode");
                    case 720 -> "720p";
                    case 900 -> "900p";
                    case 1080 -> "1080p";
                    case 1440 -> "1440p (2K)";
                    case 2160 -> "2160p (4K)";
                    default -> v + "p";
                },
                () -> hasRenderResolutionTarget(h),
                () -> h.saveGraphics(Map.of(Setting.RENDER_RESOLUTION, FOLLOW)),
                () -> !h.graphics().isOverridden(Setting.UPSCALER) && h.graphics().get(Setting.DYNAMIC_RES) == 1
                        ? txt(h, "动态分辨率已接管渲染比例", "Controlled by Dynamic Resolution") : null,
                () -> reportRenderScale(h)));

        list.add(cycle("temporal_upscaler_quality", Category.GENERAL, g2Zh, g2En,
                "第三方超分质量", "Third-Party Upscaling Quality",
                "按所选算法的原生抗锯齿 (DLAA/Native AA)、质量、均衡、性能或超级性能档设定渲染比例。",
                "Uses the selected upscaler's Quality, Balanced, Performance, Ultra Performance or Native AA / DLAA scale.",
                "upscaler quality dlaa native aa ultra performance dlss fsr xess 超分 质量 超级性能 原生抗锯齿",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.UPSCALER_QUALITY), Setting.UPSCALER_QUALITY.effectiveKey, List.of(FOLLOW, 1, 2, 3, 4),
                () -> {
                    int v = h.graphics().get(Setting.UPSCALER_QUALITY);
                    return v == 0 ? FOLLOW : v;
                },
                v -> h.saveGraphics(Map.of(Setting.UPSCALER_QUALITY, v)),
                v -> switch (v) {
                    case 1 -> txt(h, "均衡 (Balanced)", "Balanced");
                    case 2 -> txt(h, "性能 (Performance)", "Performance");
                    case 3 -> txt(h, "超级性能 (Ultra Perf)", "Ultra Performance");
                    case 4 -> txt(h, "原生抗锯齿 (Native AA)", "Native AA / DLAA");
                    default -> txt(h, "质量 (Quality)", "Quality");
                },
                () -> h.graphics().isOverridden(Setting.UPSCALER_QUALITY) && h.graphics().get(Setting.UPSCALER_QUALITY) != 0,
                () -> h.saveGraphics(Map.of(Setting.UPSCALER_QUALITY, FOLLOW)),
                () -> {
                    if (!h.graphics().isOverridden(Setting.UPSCALER)) {
                        return txt(h, "先选择第三方超分算法", "Select a third-party upscaler first");
                    }
                    if (hasRenderResolutionTarget(h)) {
                        return txt(h, "当前由 3D 渲染分辨率目标控制", "Controlled by 3D Target Render Resolution");
                    }
                    return null;
                },
                () -> reportRenderScale(h)));

        list.add(cycle("aa_method", Category.GENERAL, g2Zh, g2En,
                "抗锯齿与超分方案", "Anti-Aliasing Method",
                "TSR 是 UE5 默认的时序超分辨率，低渲染比例下最清晰稳定；FXAA 与关闭适合追求极低延迟或原生像素锐利感。",
                "TSR is UE5's temporal super resolution (recommended). TAA/FXAA/Off reduce overhead or offer crisp raw pixels.",
                "tsr taa fxaa aa anti aliasing 抗锯齿 超分 模糊 锯齿",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.AA_METHOD), Setting.AA_METHOD.effectiveKey,
                List.of(FOLLOW, 4, 2, 1, 0),
                () -> h.graphics().get(Setting.AA_METHOD),
                v -> h.saveGraphics(Map.of(Setting.AA_METHOD, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 4 -> txt(h, "TSR（推荐）", "TSR (Recommended)");
                    case 2 -> "TAA";
                    case 1 -> "FXAA";
                    default -> off(h);
                },
                () -> h.graphics().isOverridden(Setting.AA_METHOD),
                () -> h.saveGraphics(Map.of(Setting.AA_METHOD, FOLLOW)),
                engineResolutionOnly,
                () -> reportAa(h)));

        list.add(cycle("upscale_tier", Category.GENERAL, g2Zh, g2En,
                "超分辨率质量档", "Upscaling Quality",
                "快速选择内部渲染比例档位（33%–125%）。降低比例可显著提升帧率，超采样（>100%）可进一步消除高频闪烁。",
                "Quick presets for internal rendering resolution (33%-125%). Lower scales boost FPS; >100% supersamples.",
                "upscale resolution tsr scale dlss fsr supersampling 分辨率 超分 超采样 清晰度 帧率",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.RENDER_SCALE), Setting.RENDER_SCALE.effectiveKey,
                List.of(FOLLOW, 125, 100, 85, 75, 67, 58, 50, 33),
                () -> {
                    int s = h.graphics().get(Setting.RENDER_SCALE);
                    if (s == FOLLOW || s == 125 || s == 100 || s == 85 || s == 75 || s == 67 || s == 58 || s == 50 || s == 33) {
                        return s;
                    }
                    return 75;
                },
                v -> h.saveGraphics(Map.of(Setting.RENDER_SCALE, v)),
                v -> {
                    int raw = h.graphics().get(Setting.RENDER_SCALE);
                    if (raw != FOLLOW && raw != 125 && raw != 100 && raw != 85 && raw != 75 && raw != 67 && raw != 58 && raw != 50 && raw != 33) {
                        return txt(h, "自定义 (" + raw + "%)", "Custom (" + raw + "%)");
                    }
                    return switch (v) {
                        case FOLLOW -> follow(h);
                        case 125 -> txt(h, "超采样 (125%)", "Supersampling (125%)");
                        case 100 -> txt(h, "原生 (100%)", "Native (100%)");
                        case 85 -> txt(h, "超质量 (85%)", "Ultra Quality (85%)");
                        case 75 -> txt(h, "质量 (75%)", "Quality (75%)");
                        case 67 -> txt(h, "均衡 (67%)", "Balanced (67%)");
                        case 58 -> txt(h, "性能 (58%)", "Performance (58%)");
                        case 50 -> txt(h, "高帧性能 (50%)", "High Perf (50%)");
                        default -> txt(h, "超级性能 (33%)", "Ultra Perf (33%)");
                    };
                },
                () -> h.graphics().isOverridden(Setting.RENDER_SCALE),
                () -> h.saveGraphics(Map.of(Setting.RENDER_SCALE, FOLLOW)),
                manualScaleDisabled,
                () -> reportRenderScale(h)));

        list.add(slider("render_scale_custom", Category.GENERAL, g2Zh, g2En,
                "自定义渲染比例", "Custom Render Scale",
                "精细控制内部渲染分辨率百分比（33%–150%）。100% 为原生分辨率，低于 100% 提升帧率，高于 100% 为超采样抗锯齿。",
                "Fine-grained internal rendering resolution percentage (33%-150%). 100% is native; >100% supersamples.",
                "screen percentage scale resolution supersampling 渲染比例 分辨率 超采样",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false, false,
                Set.of(Setting.RENDER_SCALE), Setting.RENDER_SCALE.effectiveKey,
                33, 150, 1,
                () -> BridgeMath.clamp(h.graphics().getOrDefault(Setting.RENDER_SCALE,
                        effectiveInt(h, "r.ScreenPercentage", macPerformance(h) ? 100 : 67)), 33, 150),
                v -> h.saveGraphics(Map.of(Setting.RENDER_SCALE, v)),
                v -> v + "%",
                () -> h.graphics().isOverridden(Setting.RENDER_SCALE),
                () -> h.saveGraphics(Map.of(Setting.RENDER_SCALE, FOLLOW)),
                manualScaleDisabled,
                () -> reportRenderScale(h)));

        list.add(cycle("dynamic_res", Category.GENERAL, g2Zh, g2En,
                "动态分辨率", "Dynamic Resolution",
                "开启后，UE 会根据当前场景压力自动上下微调渲染比例以维持目标帧率，避免复杂建筑或暴雨中掉帧。",
                "Automatically adjusts internal resolution to maintain your target frame rate in heavy scenes.",
                "drs dynamic resolution fps 稳定 帧率 动态分辨率",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.DYNAMIC_RES), Setting.DYNAMIC_RES.effectiveKey,
                List.of(FOLLOW, 0, 1),
                () -> h.graphics().get(Setting.DYNAMIC_RES),
                v -> h.saveGraphics(Map.of(Setting.DYNAMIC_RES, v)),
                v -> v == FOLLOW ? txt(h, "默认（关）", "Default (Off)") : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.DYNAMIC_RES),
                () -> h.saveGraphics(Map.of(Setting.DYNAMIC_RES, FOLLOW)),
                engineResolutionOnly,
                () -> reportRawOnOff(h, "r.DynamicRes.OperationMode")));

        list.add(slider("dynamic_res_fps", Category.GENERAL, g2Zh, g2En,
                "动态分辨率目标帧率", "Dynamic Res Target FPS",
                "动态分辨率开启时力求维持的目标帧率（30–240 FPS）。",
                "Target frame rate budget used by Dynamic Resolution (30-240 FPS).",
                "target fps budget dynamic resolution 目标帧率 动态分辨率",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false, false,
                Set.of(Setting.DYNAMIC_RES_TARGET_FPS), Setting.DYNAMIC_RES_TARGET_FPS.effectiveKey,
                30, 240, 5,
                () -> h.graphics().getOrDefault(Setting.DYNAMIC_RES_TARGET_FPS, 60),
                v -> h.saveGraphics(Map.of(Setting.DYNAMIC_RES_TARGET_FPS, v)),
                v -> v + " FPS",
                () -> h.graphics().isOverridden(Setting.DYNAMIC_RES_TARGET_FPS),
                () -> h.saveGraphics(Map.of(Setting.DYNAMIC_RES_TARGET_FPS, FOLLOW)),
                () -> h.graphics().get(Setting.DYNAMIC_RES) != 1
                        ? txt(h, "需先开启「动态分辨率」", "Requires Dynamic Resolution enabled") : null,
                () -> null));

        list.add(slider("sharpen", Category.GENERAL, g2Zh, g2En,
                "画面锐化", "Image Sharpening",
                "提升方块边缘与材质纹理的清晰度。使用 TSR 低渲染比例时建议设为 25%–60%，过高会产生过锐白边。",
                "Enhances edge and texture crispness. 25%-60% pairs well with TSR upscaling.",
                "sharpen cas clarity crisp 锐化 清晰 模糊",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.SHARPEN), Setting.SHARPEN.effectiveKey,
                0, 200, 5,
                () -> h.graphics().getOrDefault(Setting.SHARPEN, macPerformance(h) ? 25 : 0),
                v -> h.saveGraphics(Map.of(Setting.SHARPEN, v)),
                v -> v == 0 ? off(h) : v + "%",
                () -> h.graphics().isOverridden(Setting.SHARPEN),
                () -> h.saveGraphics(Map.of(Setting.SHARPEN, FOLLOW)),
                () -> null,
                () -> reportPercentFloat(h, "r.Tonemapper.Sharpen")));

        addHdrDisplay(list, h);

        String fgZh = "帧生成", fgEn = "Frame Generation";
        list.add(cycle("frame_gen_backend", Category.GENERAL, fgZh, fgEn,
                "帧生成后端", "Frame Generation Backend",
                "重启渲染器后切换。HDR 输出下禁用 XeSS 帧生成，scRGB 下也禁用 DLSS 帧生成。",
                "Switches on renderer restart. HDR disables XeSS frame generation. scRGB also disables DLSS frame generation.",
                "frame generation fsr xess dlss 插帧",
                Impact.MEDIUM, ApplyTiming.RESTART_UE, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.FRAME_GEN_BACKEND), Setting.FRAME_GEN_BACKEND.effectiveKey, List.of(FOLLOW, 1, 3),
                () -> h.graphics().get(Setting.FRAME_GEN_BACKEND),
                v -> h.saveGraphics(Map.of(Setting.FRAME_GEN_BACKEND, v)),
                v -> switch (v) {
                    case 1 -> "XeSS";
                    case 3 -> "DLSS";
                    default -> "FSR";
                },
                () -> h.graphics().isOverridden(Setting.FRAME_GEN_BACKEND),
                () -> h.saveGraphics(Map.of(Setting.FRAME_GEN_BACKEND, FOLLOW)),
                () -> null, () -> h.effective().get("FrameGenBackend")));

        list.add(cycle("frame_gen_multiplier", Category.GENERAL, fgZh, fgEn,
                "帧生成倍数", "Frame Generation Multiplier",
                "所有画质档默认关闭帧生成。手动开启时，可选倍数取决于当前后端和设备。",
                "Frame generation defaults to off for all presets. Available multipliers depend on the selected backend and GPU.",
                "frame generation multiplier 插帧 倍数",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.FRAME_GEN_MULTIPLIER), Setting.FRAME_GEN_MULTIPLIER.effectiveKey, List.of(FOLLOW, 0),
                () -> h.graphics().get(Setting.FRAME_GEN_MULTIPLIER),
                v -> h.saveGraphics(Map.of(Setting.FRAME_GEN_MULTIPLIER, v)),
                v -> frameMultiplierLabel(h, v),
                () -> h.graphics().isOverridden(Setting.FRAME_GEN_MULTIPLIER),
                () -> h.saveGraphics(Map.of(Setting.FRAME_GEN_MULTIPLIER, FOLLOW)),
                () -> null, () -> {
                    int value = effectiveInt(h, "FrameGenMultiplier", FOLLOW);
                    return value == FOLLOW ? null : frameMultiplierLabel(h, value);
                }));

        list.add(cycle("show_ue_fps", Category.GENERAL, fgZh, fgEn,
                "显示 UE 帧率", "Show UE FPS",
                "在画面右下角显示 UE 帧率。帧生成生效时显示包含生成帧的最终输出帧率。",
                "Shows UE FPS in the bottom-right corner, including generated frames when frame generation is active.",
                "ue fps framerate counter overlay 帧率 计数 显示 右下角",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.SHOW_UE_FPS), null, List.of(0, 1),
                () -> h.graphics().getOrDefault(Setting.SHOW_UE_FPS, 0),
                v -> h.saveGraphics(Map.of(Setting.SHOW_UE_FPS, v)),
                v -> onOff(h, v),
                () -> h.graphics().getOrDefault(Setting.SHOW_UE_FPS, 0) != 0,
                () -> h.saveGraphics(Map.of(Setting.SHOW_UE_FPS, FOLLOW)),
                () -> null, () -> null));

        String g3Zh = "基础显示（与 MC 实时同步）", g3En = "Display (Synced with Minecraft)";
        var opts = h.minecraft().options;
        list.add(slider("vanilla_view_dist", Category.GENERAL, g3Zh, g3En,
                "渲染距离（视距）", "Render Distance",
                "同步 Minecraft 原版视距（2–32 区块）。调高将加载更多地形区块并显著增加显存和光追构建开销。",
                "Synced with Minecraft Render Distance (2-32 chunks). Higher values load more terrain and use more VRAM.",
                "view render distance chunks 视距 区块 渲染距离",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.VANILLA_SYNC, false, false, Set.of(), null,
                2, BridgeWire.MAX_VIEW_DISTANCE, 1,
                () -> opts.renderDistance().get(),
                v -> { opts.renderDistance().set(v); h.saveVanillaOptions(); },
                v -> h.chinese() ? v + " 区块" : v + " chunks",
                () -> false, () -> { opts.renderDistance().set(12); h.saveVanillaOptions(); },
                () -> null, () -> null));

        list.add(slider("vanilla_max_fps", Category.GENERAL, g3Zh, g3En,
                "最大帧率上限", "Max Framerate",
                "同步限制 UE 渲染器与 Minecraft 的帧率上限。拖至最右为无限制。",
                "Caps Unreal renderer and Minecraft frame rate. Far right is Unlimited.",
                "fps limit framerate cap 帧率 上限 限帧",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.VANILLA_SYNC, false, false, Set.of(), null,
                10, BridgeWire.UNLIMITED_FPS, 10,
                () -> opts.framerateLimit().get(),
                v -> { opts.framerateLimit().set(v); h.saveVanillaOptions(); },
                v -> v >= BridgeWire.UNLIMITED_FPS ? txt(h, "无限制", "Unlimited") : v + " FPS",
                () -> false, () -> { opts.framerateLimit().set(120); h.saveVanillaOptions(); },
                () -> null, () -> null));

        list.add(cycle("vanilla_vsync", Category.GENERAL, g3Zh, g3En,
                "垂直同步 (VSync)", "VSync",
                "同步显示器刷新率以消除画面撕裂，可能略微增加输入延迟。",
                "Synchronizes presentation with display refresh to prevent screen tearing.",
                "vsync tear refresh 垂直同步 撕裂",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.VANILLA_SYNC, false, Set.of(), null,
                List.of(0, 1),
                () -> opts.enableVsync().get() ? 1 : 0,
                v -> { opts.enableVsync().set(v == 1); h.saveVanillaOptions(); },
                v -> onOff(h, v),
                () -> false, () -> { opts.enableVsync().set(false); h.saveVanillaOptions(); },
                () -> null, () -> null));

        McClient.idleLimit().ifPresent(limit -> list.add(cycle("vanilla_afk_fps", Category.GENERAL, g3Zh, g3En,
                "空闲时降低帧率", "Reduce FPS When Idle",
                "窗口最小化或长时间无操作时自动降低 UE 帧率以省电降温。",
                "Throttles Unreal frame rate when minimized or AFK to save power.",
                "afk idle power minimize 空闲 省电 降帧",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.VANILLA_SYNC, false, Set.of(), null,
                List.of(0, 1),
                () -> limit.enabled(opts) ? 1 : 0,
                v -> {
                    limit.enable(opts, v == 1);
                    h.saveVanillaOptions();
                },
                v -> v == 1 ? txt(h, "离开时降帧", "AFK & Minimized") : txt(h, "仅最小化时", "Minimized Only"),
                () -> false, () -> { limit.enable(opts, false); h.saveVanillaOptions(); },
                () -> null, () -> null)));

        list.add(cycle("vanilla_fullscreen", Category.GENERAL, g3Zh, g3En,
                "无边框全屏", "Borderless Fullscreen",
                "控制 UE 渲染窗口的无边框全屏状态，游戏中也可随时按 F11 切换。",
                "Controls Unreal's borderless fullscreen window. Also toggled with F11.",
                "fullscreen window borderless f11 全屏 窗口",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.VANILLA_SYNC, false, Set.of(), null,
                List.of(0, 1),
                () -> McWindow.fullscreen(h.minecraft().getWindow()) ? 1 : 0,
                v -> {
                    boolean want = v == 1;
                    opts.fullscreen().set(want);
                    McWindow.requestFullscreen(h.minecraft().getWindow(), want);
                    h.saveVanillaOptions();
                },
                v -> onOff(h, v),
                () -> false, () -> {
                    opts.fullscreen().set(false);
                    McWindow.requestFullscreen(h.minecraft().getWindow(), false);
                    h.saveVanillaOptions();
                },
                () -> null, () -> null));

        list.add(cycle("window_resolution", Category.GENERAL, g3Zh, g3En,
                "窗口分辨率预设", "Window Size Preset",
                "窗口模式下将 UE 与 Minecraft 窗口一键调整为标准分辨率（自动限制在当前显示器工作区内）。无边框全屏下始终匹配显示器原生分辨率。",
                "Resizes the Unreal and Minecraft window to a standard preset in Windowed mode (clamped to display work area). Borderless fullscreen always uses native display resolution.",
                "window resolution size 720p 900p 1080p 1440p 4k 窗口 分辨率 尺寸",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.ACTION, false,
                Set.of(Setting.WINDOW_RESIZE_REQUEST), Setting.WINDOW_RESIZE_REQUEST.effectiveKey,
                List.of(1, 2, 3, 4, 5),
                () -> currentWindowPreset(h),
                v -> {
                    try {
                        h.graphics().requestWindowPreset(v);
                        int[] dim = WINDOW_PRESETS[BridgeMath.clamp(v - 1, 0, WINDOW_PRESETS.length - 1)];
                        h.notifyInfo("已请求调整窗口为 " + dim[0] + "×" + dim[1],
                                "Requested window size " + dim[0] + "×" + dim[1]);
                    } catch (IOException e) {
                        h.notifyError("无法请求调整窗口大小", "Could not request window resize", e);
                    }
                },
                v -> {
                    if (v >= 1 && v <= WINDOW_PRESETS.length) {
                        return WINDOW_PRESETS[v - 1][0] + "×" + WINDOW_PRESETS[v - 1][1];
                    }
                    int[] cur = currentOutputSize(h);
                    return txt(h, "自定义 (" + cur[0] + "×" + cur[1] + ")", "Custom (" + cur[0] + "×" + cur[1] + ")");
                },
                () -> false, () -> {},
                () -> McWindow.fullscreen(h.minecraft().getWindow())
                        ? txt(h, "无边框全屏自动匹配显示器原生分辨率，关闭全屏后可调整窗口尺寸",
                                "Borderless fullscreen uses native display resolution; disable fullscreen to resize window")
                        : null,
                () -> {
                    String out = h.effective().get("RenderOutput");
                    return out != null && !out.equals("0x0") ? out.replace('x', '×') : null;
                }));
    }

    private static void addHdrDisplay(List<OptionEntry> list, Host h) {
        String zh = "原生 HDR", en = "Native HDR";
        list.add(cycle("hdr_output", Category.GENERAL, zh, en,
                "HDR 输出", "HDR Output",
                "默认关闭。自动模式按系统和显示器报告选择输出。已在系统启用 HDR、但屏幕未报告峰值时可选开启。不支持时保留 SDR。",
                "Off by default. Auto checks the display and OS. Use On if system HDR is enabled but peak data is missing. Unsupported displays keep SDR.",
                "hdr sdr scrgb hdr10 pq 高动态范围 显示器", Impact.LOW, ApplyTiming.INSTANT,
                Persistence.KEPT_ON_PRESET, false, Set.of(Setting.HDR_OUTPUT), Setting.HDR_OUTPUT.effectiveKey,
                List.of(0, 1, 2), () -> h.graphics().getOrDefault(Setting.HDR_OUTPUT, 0),
                v -> h.saveGraphics(Map.of(Setting.HDR_OUTPUT, v)),
                v -> {
                    String mode = v == 1 ? txt(h, "自动", "Auto") : onOff(h, v);
                    String format = h.effective().get("HdrFormat");
                    if (HdrDisplay.active(h.effective()) || "SDR".equals(format)) return mode + " · " + format;
                    return mode;
                },
                () -> h.graphics().getOrDefault(Setting.HDR_OUTPUT, 0) != 0,
                () -> h.saveGraphics(Map.of(Setting.HDR_OUTPUT, FOLLOW)),
                () -> null, () -> HdrDisplay.report(h.effective(), h.chinese())));
        list.add(hdrSlider(h, Setting.HDR_PEAK_NITS, "HDR 峰值亮度", "Peak Brightness",
                "最左为自动。按显示器峰值设置，过高会丢失亮部细节。左右方向键可微调。",
                "Drag to the left edge for Auto. Match the display's peak to preserve bright detail. Use arrow keys to fine-tune."));
        list.add(hdrSlider(h, Setting.HDR_PAPER_WHITE_NITS, "场景参考白", "Paper White",
                "设置场景中普通白色表面的亮度。调低可为阳光、火焰和反光留出更多亮度空间。",
                "Sets the brightness of diffuse white surfaces. Lower values leave more room for bright highlights."));
        list.add(hdrSlider(h, Setting.HDR_UI_NITS, "界面亮度", "UI Brightness",
                "独立调节菜单、文字和物品栏的白色亮度。只在 HDR 输出时生效。",
                "Adjusts white in menus, text and the inventory independently of the world. Only affects HDR output."));
        list.add(action("hdr_calibration", Category.GENERAL, zh, en,
                "HDR 亮度校准", "Calibrate HDR",
                "进入世界并启用 HDR 后可用。对照测试图调节亮度，12 秒后自动返回，按 Esc 提前退出。",
                "Available in a world with HDR active. Adjust brightness against the chart. Returns after 12 seconds or on Esc.",
                "hdr calibration nits white black levels 亮度 校准 暗阶 测试图", Impact.NONE, ApplyTiming.INSTANT,
                Persistence.ACTION, false, h::startHdrCalibration, () -> {
                    if (h.minecraft().level == null) return txt(h, "请先进入世界", "Enter a world first");
                    if (RenderModeController.INSTANCE.available() && !RenderModeController.INSTANCE.active()) {
                        return txt(h, "请先启用 VoxGlint", "Enable VoxGlint first");
                    }
                    if (h.graphics().getOrDefault(Setting.HDR_OUTPUT, 0) == 0) return txt(h, "请先启用 HDR", "Enable HDR first");
                    if (!HdrDisplay.active(h.effective())) return HdrDisplay.report(h.effective(), h.chinese());
                    if (!"0".equals(h.effective().get(Setting.HDR_CALIBRATION_REQUEST.effectiveKey))) {
                        return txt(h, "等待渲染器就绪", "Waiting for renderer");
                    }
                    return null;
                }));
    }

    private static OptionEntry hdrSlider(Host h, Setting setting, String zh, String en, String descZh, String descEn) {
        boolean peak = setting == Setting.HDR_PEAK_NITS;
        int defaultValue = peak ? 0 : HdrDisplay.DEFAULT_WHITE_NITS;
        return slider(setting.key, Category.GENERAL, "原生 HDR", "Native HDR", zh, en, descZh, descEn,
                "hdr nits luminance peak brightness paper white ui 亮度 尼特 校准", Impact.NONE,
                ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true, Set.of(setting), setting.effectiveKey,
                setting.min, setting.max, peak ? 10 : 1,
                () -> h.graphics().getOrDefault(setting, defaultValue),
                v -> h.saveGraphics(Map.of(setting, v)),
                v -> v == 0 ? txt(h, "自动", "Auto") : v + txt(h, " 尼特", " nits"),
                () -> h.graphics().getOrDefault(setting, defaultValue) != defaultValue,
                () -> h.saveGraphics(Map.of(setting, FOLLOW)),
                () -> h.graphics().getOrDefault(Setting.HDR_OUTPUT, 0) == 0 ? txt(h, "请先启用 HDR", "Enable HDR first") : null,
                () -> {
                    if (!HdrDisplay.active(h.effective())) return HdrDisplay.report(h.effective(), h.chinese());
                    int value = effectiveInt(h, setting.effectiveKey, 0);
                    return value > 0 ? value + txt(h, " 尼特", " nits") : null;
                });
    }

    // -------------------------------------------------------------------------
    // 2. LIGHTING & SHADOWS
    // -------------------------------------------------------------------------
    private static void addLighting(List<OptionEntry> list, Host h) {
        String g1Zh = "全局光照与反射", g1En = "Global Illumination & Reflections";
        list.add(cycle("voxel_gi", Category.LIGHTING, g1Zh, g1En,
                "软件光追方式", "Software Tracing Method",
                "仅在软件光追模式下生效，默认使用软件 Lumen。手动选择体素 DDA 并开启全局光照后，按附近方块的形状与透光颜色计算间接光，水面使用 SSR。缺少体素数据时回退到软件 Lumen，不支持时使用光栅化。",
                "Software RT defaults to software Lumen. Select voxel DDA and enable GI to trace nearby block shapes and colored glass, with SSR on water. Missing voxel data falls back to software Lumen if available, otherwise rasterization. Hardware RT and raster settings are unaffected.",
                "voxel dda software lumen cache 体素 软件 追踪 辐照度 缓存 时空 降噪",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.VOXEL_GI), Setting.VOXEL_GI.effectiveKey,
                List.of(0, 1),
                () -> h.graphics().getOrDefault(Setting.VOXEL_GI, BridgeGraphicsSettings.DEFAULT_VOXEL_GI),
                v -> h.saveGraphics(Map.of(Setting.VOXEL_GI, v)),
                v -> v == 1 ? txt(h, "体素 DDA", "Voxel DDA") : txt(h, "软件 Lumen", "Software Lumen"),
                () -> h.graphics().isOverridden(Setting.VOXEL_GI),
                () -> h.saveGraphics(Map.of(Setting.VOXEL_GI, FOLLOW)),
                // A device without Lumen may currently report raster fallback. Allow selecting DDA to leave it.
                () -> null,
                () -> reportHwrt(h)));
        list.add(cycle("gi_mode", Category.LIGHTING, g1Zh, g1En,
                "全局光照 (GI)", "Global Illumination",
                "控制方块间的间接光和色彩溢出。体素 DDA 的档位影响追踪距离、采样数与缓存刷新频率。关闭后使用 Minecraft 天空光和方块光补光。",
                "Controls indirect light and color bleed. Voxel DDA quality changes trace distance, sampling and cache refresh. Off uses Minecraft sky and block light.",
                "lumen gi indirect global illumination bounce cinematic 全局光照 间接光 补光 光栅 电影级",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HARDWARE_GI, Setting.GI_QUALITY), Setting.HARDWARE_GI.effectiveKey,
                List.of(FOLLOW, 0, 1, 2, 3, 4),
                () -> {
                    int hw = h.graphics().get(Setting.HARDWARE_GI);
                    if (hw == 0) return 0;
                    int q = h.graphics().get(Setting.GI_QUALITY);
                    if (q != FOLLOW) return q;
                    return hw == 1 ? 2 : FOLLOW;
                },
                v -> {
                    if (v == FOLLOW) {
                        h.saveGraphics(Map.of(Setting.HARDWARE_GI, FOLLOW, Setting.GI_QUALITY, FOLLOW));
                    } else if (v == 0) {
                        h.saveGraphics(Map.of(Setting.HARDWARE_GI, 0, Setting.GI_QUALITY, FOLLOW));
                    } else {
                        h.saveGraphics(Map.of(Setting.HARDWARE_GI, 1, Setting.GI_QUALITY, v));
                    }
                },
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 0 -> txt(h, "关闭（MC 原版补光）", "Off (MC Vertex Fill)");
                    case 1 -> txt(h, "低", "Low");
                    case 2 -> txt(h, "高", "High");
                    case 3 -> txt(h, "极高", "Epic");
                    default -> txt(h, "电影级", "Cinematic");
                },
                () -> h.graphics().isOverridden(Setting.HARDWARE_GI) || h.graphics().isOverridden(Setting.GI_QUALITY),
                () -> h.saveGraphics(Map.of(Setting.HARDWARE_GI, FOLLOW, Setting.GI_QUALITY, FOLLOW)),
                () -> isRasterPath(h) ? txt(h, "需切至硬件或软件光追", "Requires hardware or software tracing") : null,
                () -> {
                    if (h.effective().isEmpty()) return null;
                    if (isVoxelGiActive(h)) {
                        String tier = h.effective().getOrDefault("VoxelGiTier", "-");
                        return txt(h, "体素 DDA (档位 " + tier + ")", "Voxel DDA (Tier " + tier + ")");
                    }
                    if (!"1".equals(h.effective().get("LumenGi"))) {
                        return txt(h, "MC 原版补光", "MC Vertex Fill");
                    }
                    String tier = h.effective().getOrDefault("sg.GlobalIlluminationQuality", "-");
                    return "1".equals(h.effective().get("HardGi"))
                            ? txt(h, "Lumen 硬件 (档位 " + tier + ")", "Lumen HWRT (Tier " + tier + ")")
                            : txt(h, "Lumen 软件 (档位 " + tier + ")", "Lumen SWRT (Tier " + tier + ")");
                }));

        list.add(cycle("lumen_gi_tracing", Category.LIGHTING, g1Zh, g1En,
                "Lumen GI 追踪方式", "Lumen GI Tracing Mode",
                "切换 Lumen 全局光照的射线求交模式：硬件 Surface Cache 性能最佳（洞穴内自动临时升至 Hit Lighting）；硬件 Hit Lighting 全场景逐命中点着色画质最高（电影级默认）；软件追踪 GI 仅关闭 GI 硬件光追（因流式地形无距离场，屏幕外依赖屏幕追踪）。",
                "Selects Lumen GI tracing: Hardware Surface Cache (fastest, auto Hit Lighting in caves), Hardware Hit Lighting (highest quality everywhere, Cinematic default), or Software GI (disables GI HWRT; screen-trace focused because streamed terrain has no SDF).",
                "lumen gi hit lighting surface cache software hardware tracing 硬件 软件 命中点 表面缓存 追踪",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_GI), Setting.HIGH_VISUAL_GI.effectiveKey,
                List.of(FOLLOW, 0, 2, 1),
                () -> h.graphics().get(Setting.HIGH_VISUAL_GI),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_GI, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 0 -> txt(h, "硬件 · Surface Cache", "HW Surface Cache");
                    case 2 -> txt(h, "硬件 · Hit Lighting", "HW Hit Lighting");
                    default -> txt(h, "软件追踪 GI", "Software GI");
                },
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_GI),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_GI, FOLLOW)),
                () -> {
                    if (isRasterPath(h)) return txt(h, "当前为光栅化模式", "Raster mode active");
                    if (isVoxelGiActive(h)) return txt(h, "正在使用体素 DDA。切换至软件 Lumen 后可查看此项。", "Voxel DDA active. Switch to software Lumen to inspect this setting.");
                    if (!isLumenGiActive(h)) return txt(h, "需先开启 Lumen 全局光照", "Requires Lumen GI enabled");
                    if (isSoftwarePath(h)) return txt(h, "当前渲染模式已固定为软件光追 Lumen", "Fixed to Software tracing in Software Lumen mode");
                    return null;
                },
                () -> {
                    if (h.effective().isEmpty()) return null;
                    if (!"1".equals(h.effective().get("LumenGi"))) return off(h);
                    if (!"1".equals(h.effective().get("HardGi"))) return txt(h, "软件追踪", "Software Tracing");
                    if ("1".equals(h.effective().get("r.Lumen.HardwareRayTracing.LightingMode"))) {
                        return "1".equals(h.effective().get("CaveHitLighting")) && h.graphics().get(Setting.HIGH_VISUAL_GI) != 2 && presetIndex(h.quality()) != 4
                                ? txt(h, "Surface Cache（洞穴临时 Hit Lighting）", "Surface Cache (Cave Hit Lighting)")
                                : txt(h, "硬件 Hit Lighting", "HW Hit Lighting");
                    }
                    return txt(h, "硬件 Surface Cache", "HW Surface Cache");
                }));

        list.add(cycle("refl_mode", Category.LIGHTING, g1Zh, g1En,
                "反射质量", "Reflection Quality",
                "控制金属、湿润地面和冰块的反射。体素模式追踪附近方块，水面单独使用 SSR。Lumen 模式下极高和电影级默认全分辨率。",
                "Controls glossy surfaces including metals, wet blocks and ice. Voxel DDA traces nearby blocks and uses SSR on water. Lumen defaults to full resolution on Epic and Cinematic.",
                "reflection ssr lumen mirror water cinematic 反射 倒影 水面 镜面 电影级",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HARDWARE_REFLECTIONS, Setting.REFLECTION_QUALITY), Setting.HARDWARE_REFLECTIONS.effectiveKey,
                List.of(FOLLOW, 0, 1, 2, 3, 4),
                () -> {
                    int hw = h.graphics().get(Setting.HARDWARE_REFLECTIONS);
                    if (hw == 0) return 0;
                    int q = h.graphics().get(Setting.REFLECTION_QUALITY);
                    if (q != FOLLOW) return q;
                    return hw == 1 ? 2 : FOLLOW;
                },
                v -> {
                    if (v == FOLLOW) {
                        h.saveGraphics(Map.of(Setting.HARDWARE_REFLECTIONS, FOLLOW, Setting.REFLECTION_QUALITY, FOLLOW));
                    } else if (v == 0) {
                        h.saveGraphics(Map.of(Setting.HARDWARE_REFLECTIONS, 0, Setting.REFLECTION_QUALITY, FOLLOW));
                    } else {
                        h.saveGraphics(Map.of(Setting.HARDWARE_REFLECTIONS, 1, Setting.REFLECTION_QUALITY, v));
                    }
                },
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 0 -> txt(h, "屏幕空间反射 (SSR)", "Screen-Space (SSR)");
                    case 1 -> txt(h, "中", "Medium");
                    case 2 -> txt(h, "高", "High");
                    case 3 -> txt(h, "极高", "Epic");
                    default -> txt(h, "电影级", "Cinematic");
                },
                () -> h.graphics().isOverridden(Setting.HARDWARE_REFLECTIONS) || h.graphics().isOverridden(Setting.REFLECTION_QUALITY),
                () -> h.saveGraphics(Map.of(Setting.HARDWARE_REFLECTIONS, FOLLOW, Setting.REFLECTION_QUALITY, FOLLOW)),
                () -> isRasterPath(h) ? txt(h, "当前为光栅化模式，已自动使用 SSR", "Raster mode active (using SSR)") : null,
                () -> {
                    if (h.effective().isEmpty()) return null;
                    if ("1".equals(h.effective().get("VoxelReflections"))) return txt(h, "体素 DDA · 水面 SSR", "Voxel DDA · Water SSR");
                    boolean lumenRefl = "1".equals(h.effective().get("LumenReflections")) || "1".equals(h.effective().get("HardReflections"));
                    if (!lumenRefl) return txt(h, "屏幕空间反射 (SSR)", "SSR");
                    String tier = h.effective().getOrDefault("sg.ReflectionQuality", "-");
                    return "1".equals(h.effective().get("HardReflections"))
                            ? txt(h, "Lumen 硬件 (档位 " + tier + ")", "Lumen HWRT (Tier " + tier + ")")
                            : txt(h, "Lumen 软件 (档位 " + tier + ")", "Lumen SWRT (Tier " + tier + ")");
                }));

        list.add(cycle("lumen_refl_tracing", Category.LIGHTING, g1Zh, g1En,
                "Lumen 反射追踪方式", "Lumen Reflection Tracing",
                "在硬件光追模式下，可单独决定 Lumen 反射走硬件光线追踪还是软件屏幕追踪（均衡档默认采用硬件 GI + 软件反射混合模式以提升帧率）。",
                "Chooses hardware ray tracing or software tracing independently for Lumen reflections (Balanced uses HW GI + SW reflections by default).",
                "lumen reflection hardware software tracing 反射 硬件 软件 追踪",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.REFLECTION_HARDWARE_TRACING), Setting.REFLECTION_HARDWARE_TRACING.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.REFLECTION_HARDWARE_TRACING),
                v -> h.saveGraphics(Map.of(Setting.REFLECTION_HARDWARE_TRACING, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 1 -> txt(h, "硬件光追反射", "Hardware RT");
                    default -> txt(h, "软件追踪反射", "Software Tracing");
                },
                () -> h.graphics().isOverridden(Setting.REFLECTION_HARDWARE_TRACING),
                () -> h.saveGraphics(Map.of(Setting.REFLECTION_HARDWARE_TRACING, FOLLOW)),
                () -> {
                    if (isRasterPath(h)) return txt(h, "当前为光栅化模式（使用 SSR）", "Raster mode active (using SSR)");
                    if (!isLumenReflectionsActive(h)) return txt(h, "需先开启 Lumen 反射", "Requires Lumen reflections enabled");
                    if (isSoftwarePath(h)) return txt(h, "当前渲染模式已固定为软件追踪", "Fixed to Software tracing in Software Lumen mode");
                    return null;
                },
                () -> {
                    String raw = h.effective().get("r.Lumen.Reflections.HardwareRayTracing");
                    if (raw == null) return null;
                    return "0".equals(raw) ? txt(h, "软件追踪", "Software Tracing") : txt(h, "硬件光追", "Hardware RT");
                }));

        list.add(cycle("translucency_refl", Category.LIGHTING, g1Zh, g1En,
                "半透明前层反射", "Translucency Reflections",
                "为玻璃、染色玻璃等半透明材质启用高精度 Lumen 前层镜面反射。",
                "Enables high-quality Lumen front-layer reflections on glass and translucent blocks.",
                "glass translucent reflection 玻璃 半透明 反射",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.TRANSLUCENCY_REFLECTIONS), Setting.TRANSLUCENCY_REFLECTIONS.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.TRANSLUCENCY_REFLECTIONS),
                v -> h.saveGraphics(Map.of(Setting.TRANSLUCENCY_REFLECTIONS, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.TRANSLUCENCY_REFLECTIONS),
                () -> h.saveGraphics(Map.of(Setting.TRANSLUCENCY_REFLECTIONS, FOLLOW)),
                () -> !isLumenReflectionsActive(h) ? txt(h, "需开启 Lumen 反射", "Requires Lumen reflections") : null,
                () -> reportRawOnOff(h, "TranslucencyReflections")));

        String g2Zh = "太阳与月亮阴影（CSM / VSM / 光追）", g2En = "Sun & Moon Shadows (CSM / VSM / RT)";
        list.add(cycle("shadow_backend", Category.LIGHTING, g2Zh, g2En,
                "阴影贴图方案 (CSM / VSM)", "Shadow Map Backend (CSM / VSM)",
                Platform.isMac()
                        ? "均衡和高档默认用 CSM，纯光栅高和极高用调优 VSM，电影级和手动选择的性能档用原生 VSM。自动选中的性能档保留调优 VSM。"
                        : "均衡和高档默认用 CSM，性能、纯光栅高和极高用调优 VSM，电影级用原生 VSM。切换到纯光栅时默认的 CSM 会改用调优 VSM。",
                Platform.isMac()
                        ? "Balanced and High use CSM. Raster High, Ultra and automatic Performance use tuned VSM. Cinematic and manually selected Performance use native VSM."
                        : "Balanced and High use CSM. Performance, Raster High and Ultra use tuned VSM. Cinematic uses native VSM. Pure raster replaces default CSM with tuned VSM.",
                "csm vsm virtual cascade shadow map backend 阴影 级联 虚拟阴影 方案 切换",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_SHADOWS), Setting.HIGH_VISUAL_SHADOWS.effectiveKey,
                List.of(FOLLOW, 0, 1, 2),
                () -> h.graphics().get(Setting.HIGH_VISUAL_SHADOWS),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_SHADOWS, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 0 -> txt(h, "CSM（级联阴影贴图）", "CSM (Cascaded)");
                    case 1 -> txt(h, "VSM · 调优缓存", "VSM (Tuned Cache)");
                    default -> txt(h, "VSM · 原生完整", "VSM (Native)");
                },
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_SHADOWS),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_SHADOWS, FOLLOW)),
                () -> null,
                () -> {
                    String vsm = h.effective().get("r.Shadow.Virtual.Enable");
                    if (vsm == null) return null;
                    if ("0".equals(vsm)) return "CSM";
                    return "1".equals(h.effective().get("mcue.HighVisual.RigidTerrainShadowCache"))
                            ? txt(h, "VSM（调优缓存）", "VSM (Tuned)")
                            : txt(h, "VSM（原生）", "VSM (Native)");
                }));

        list.add(cycle("dir_shadow_method", Category.LIGHTING, g2Zh, g2En,
                "日月硬件光追阴影", "Sun & Moon Ray-Traced Shadows",
                "默认关闭，日月使用上方的阴影贴图方案。开启后可获得更柔和的阴影边缘，但水面的太阳和月亮高光可能穿透墙体和山体遮挡。Lumen 硬件光追独立设置。",
                "Off by default. Uses the shadow map backend above. When enabled, ray-traced shadows can have softer edges, but sun and moon highlights on water may shine through walls and terrain. Lumen hardware ray tracing is configured separately.",
                "vsm csm raytraced shadow sun moon 虚拟阴影 光追阴影 方向光",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.DIRECTIONAL_SHADOWS), Setting.DIRECTIONAL_SHADOWS.effectiveKey,
                List.of(FOLLOW, 0, 1),
                () -> h.graphics().get(Setting.DIRECTIONAL_SHADOWS),
                v -> h.saveGraphics(Map.of(Setting.DIRECTIONAL_SHADOWS, v)),
                v -> v == FOLLOW ? follow(h) : v == 1 ? txt(h, "硬件光追阴影", "Ray-Traced Shadows") : txt(h, "阴影贴图 (CSM/VSM)", "Shadow Maps (CSM/VSM)"),
                () -> h.graphics().isOverridden(Setting.DIRECTIONAL_SHADOWS),
                () -> h.saveGraphics(Map.of(Setting.DIRECTIONAL_SHADOWS, FOLLOW)),
                () -> isRayTracingUnavailable(h) ? txt(h, "当前渲染器不支持硬件光追阴影", "Hardware ray-traced shadows are unavailable") : null,
                () -> {
                    String raw = h.effective().get("DirectionalRayShadows");
                    if (raw == null) return null;
                    return "1".equals(raw) ? txt(h, "硬件光追阴影", "Ray-Traced") : txt(h, "阴影贴图", "Shadow Maps");
                }));

        list.add(cycle("shadow_quality", Category.LIGHTING, g2Zh, g2En,
                "阴影质量", "Shadow Quality",
                "控制 UE 阴影扩展性档位（sg.ShadowQuality），影响阴影过滤精度、VSM 物理页池与远景质量。电影级对应 UE @Cine（8192 页池与全分 MegaLights）。",
                "Controls UE sg.ShadowQuality scalability tier (1-4). Cinematic unlocks UE @Cine (8192 VSM pages and full-res MegaLights).",
                "shadow vsm csm sun moon cinematic 阴影 影子 清晰度 电影级",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.SHADOW_QUALITY), Setting.SHADOW_QUALITY.effectiveKey,
                List.of(FOLLOW, 1, 2, 3, 4),
                () -> h.graphics().get(Setting.SHADOW_QUALITY),
                v -> h.saveGraphics(Map.of(Setting.SHADOW_QUALITY, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 1 -> txt(h, "低", "Low");
                    case 2 -> txt(h, "中", "Medium");
                    case 3 -> txt(h, "高", "High");
                    default -> txt(h, "电影级", "Cinematic");
                },
                () -> h.graphics().isOverridden(Setting.SHADOW_QUALITY),
                () -> h.saveGraphics(Map.of(Setting.SHADOW_QUALITY, FOLLOW)),
                () -> null,
                () -> h.effective().get("sg.ShadowQuality")));

        list.add(slider("csm_distance", Category.LIGHTING, g2Zh, g2En,
                "CSM 阴影距离", "CSM Shadow Distance",
                Platform.isMac() ? "CSM 最大距离为 48–160 格，均衡档默认 80 格，高档 96 格，电影级和手动选择的性能档 160 格。"
                        : "控制级联阴影贴图 (CSM) 覆盖的最远距离（48–160 格；性能 64 / 均衡 80 / 高 96）。距离越小近景阴影像素密度越高、边缘越锐利。",
                Platform.isMac() ? "CSM covers 48–160 blocks. Defaults are 80 on Balanced, 96 on High and 160 on Cinematic or manually selected Performance."
                        : "Maximum distance covered by Cascaded Shadow Maps (48-160 blocks; 64/80/96 across Performance/Balanced/High).",
                "csm distance range blocks shadow 级联 阴影 距离",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false, false,
                Set.of(Setting.HIGH_VISUAL_CSM_DISTANCE), Setting.HIGH_VISUAL_CSM_DISTANCE.effectiveKey,
                48, 160, 8,
                () -> h.graphics().getOrDefault(Setting.HIGH_VISUAL_CSM_DISTANCE, effectiveInt(h, "HighVisualCsmDistanceBlocks", 96)),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_CSM_DISTANCE, v)),
                v -> h.graphics().isOverridden(Setting.HIGH_VISUAL_CSM_DISTANCE)
                        ? v + (h.chinese() ? " 格" : " blocks") : follow(h),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_CSM_DISTANCE),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_CSM_DISTANCE, FOLLOW)),
                () -> !isCsmActive(h) ? txt(h, "当前使用 VSM，切至 CSM 后生效", "Requires CSM shadow backend") : null,
                () -> {
                    String raw = h.effective().get("HighVisualCsmDistanceBlocks");
                    if (raw == null || "0".equals(raw)) return null;
                    return raw + (h.chinese() ? " 格" : " blocks");
                }));

        list.add(cycle("csm_cascades", Category.LIGHTING, g2Zh, g2En,
                "CSM 级联数量", "CSM Cascade Count",
                Platform.isMac() ? "控制太阳和月亮的 CSM 阴影级联数。均衡默认 3 级，手动选择性能档或高及以上默认 4 级。"
                        : "控制太阳/月亮 CSM 阴影分层的级联数（3 或 4）。性能/均衡默认 3 级，高及以上默认 4 级。",
                "Number of directional CSM shadow cascades (3 or 4).",
                "csm cascades count shadow 级联 数量 阴影",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_CSM_CASCADES), Setting.HIGH_VISUAL_CSM_CASCADES.effectiveKey,
                List.of(FOLLOW, 3, 4),
                () -> h.graphics().get(Setting.HIGH_VISUAL_CSM_CASCADES),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_CSM_CASCADES, v)),
                v -> v == FOLLOW ? follow(h) : v + (h.chinese() ? " 级" : " cascades"),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_CSM_CASCADES),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_CSM_CASCADES, FOLLOW)),
                () -> !isCsmActive(h) ? txt(h, "当前使用 VSM，切至 CSM 后生效", "Requires CSM shadow backend") : null,
                () -> h.effective().get("r.Shadow.CSM.MaxCascades")));

        list.add(cycle("csm_resolution", Category.LIGHTING, g2Zh, g2En,
                "CSM 贴图分辨率", "CSM Shadow Resolution",
                "每级 CSM 阴影贴图的单边分辨率（1024 / 1536 / 2048 / 4096）。仅在切至 CSM 后端时生效；性能/均衡默认 1024，高默认 1536，纯光栅模式默认已启用 VSM。",
                "Per-cascade shadow map resolution when CSM is selected (1024 / 1536 / 2048 / 4096). Pure raster presets default to Tuned VSM.",
                "csm resolution texel shadow 级联 阴影 分辨率 锯齿",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_CSM_RESOLUTION), Setting.HIGH_VISUAL_CSM_RESOLUTION.effectiveKey,
                List.of(FOLLOW, 1024, 1536, 2048, 4096),
                () -> h.graphics().get(Setting.HIGH_VISUAL_CSM_RESOLUTION),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_CSM_RESOLUTION, v)),
                v -> v == FOLLOW ? follow(h) : v + "×" + v,
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_CSM_RESOLUTION),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_CSM_RESOLUTION, FOLLOW)),
                () -> !isCsmActive(h) ? txt(h, "当前使用 VSM，切至 CSM 后生效", "Requires CSM shadow backend") : null,
                () -> {
                    String raw = h.effective().get("r.Shadow.MaxCSMResolution");
                    return raw == null ? null : raw + "×" + raw;
                }));

        list.add(cycle("csm_page_cull", Category.LIGHTING, g2Zh, g2En,
                "CSM 地形分页裁剪", "CSM Terrain Page Culling",
                "在 CSM 阴影通道中剔除视锥外地形分页以降低阴影绘制调用（默认开启）。",
                "Culls off-frustum terrain pages during CSM shadow passes to reduce draw cost (on by default).",
                "csm cull pages terrain shadow 级联 裁剪 阴影 优化",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_SHADOW_PAGE_CULL), Setting.HIGH_VISUAL_SHADOW_PAGE_CULL.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.HIGH_VISUAL_SHADOW_PAGE_CULL),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_SHADOW_PAGE_CULL, v)),
                v -> v == FOLLOW ? txt(h, "默认（开）", "Default (On)") : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_SHADOW_PAGE_CULL),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_SHADOW_PAGE_CULL, FOLLOW)),
                () -> !isCsmActive(h) ? txt(h, "当前使用 VSM，切至 CSM 后生效", "Requires CSM shadow backend") : null,
                () -> reportRawOnOff(h, "mcue.Shadows.CsmCullTerrainPages")));

        list.add(slider("vsm_shadow_rays", Category.LIGHTING, g2Zh, g2En,
                "VSM 方向光采样射线 (SMRT)", "VSM Directional Shadow Rays (SMRT)",
                "使用虚拟阴影贴图 (VSM) 时每像素追踪的软阴影射线数（1–16；极高默认 8，电影级默认 16）。提高可减少软阴影半影噪点。",
                "SMRT rays per pixel for sun/moon Virtual Shadow Maps (1-16; Ultra 8, Cinematic 16).",
                "smrt shadow rays vsm noise 射线 阴影采样 虚拟阴影",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false, false,
                Set.of(Setting.SHADOW_RAYS), Setting.SHADOW_RAYS.effectiveKey,
                1, 16, 1,
                () -> h.graphics().getOrDefault(Setting.SHADOW_RAYS,
                        effectiveInt(h, "r.Shadow.Virtual.SMRT.RayCountDirectional", macPerformance(h) ? 16 : 8)),
                v -> h.saveGraphics(Map.of(Setting.SHADOW_RAYS, v)),
                v -> h.graphics().isOverridden(Setting.SHADOW_RAYS) ? Integer.toString(v) : follow(h),
                () -> h.graphics().isOverridden(Setting.SHADOW_RAYS),
                () -> h.saveGraphics(Map.of(Setting.SHADOW_RAYS, FOLLOW)),
                () -> !isVsmActive(h) ? txt(h, "当前使用 CSM，切至 VSM 后生效", "Requires VSM shadow backend") : null,
                () -> h.effective().get("r.Shadow.Virtual.SMRT.RayCountDirectional")));

        list.add(slider("local_shadow_range", Category.LIGHTING, g2Zh, g2En,
                "局部光源阴影距离", "Local Light Shadow Range",
                Platform.isMac() ? "限制方块光源投射阴影的距离（8–80 格）。均衡默认 16 格，高 24 格，极高 48 格。电影级和手动选择的性能档使用原生 VSM，不限制距离。"
                        : "限制火把、灯笼等方块局部光源投射阴影的最大距离（8–80 格；性能 12 / 均衡 16 / 高 24 / 极高 48）。VSM 原生模式（电影级）不截断距离。",
                Platform.isMac() ? "Block light shadow range (8–80 blocks). Balanced uses 16, High 24 and Ultra 48. Cinematic and manually selected Performance use uncapped Native VSM."
                        : "Maximum distance in blocks for point/block lights to cast shadows (8-80; 12/16/24/48 across tiers). Uncapped in Native VSM (Cinematic).",
                "local point light shadow range distance 局部 光源 阴影 距离",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false, false,
                Set.of(Setting.HIGH_VISUAL_LOCAL_SHADOW_RANGE), Setting.HIGH_VISUAL_LOCAL_SHADOW_RANGE.effectiveKey,
                8, 80, 4,
                () -> h.graphics().getOrDefault(Setting.HIGH_VISUAL_LOCAL_SHADOW_RANGE, Math.max(8, effectiveInt(h, "HighVisualLocalShadowRange", 24))),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_LOCAL_SHADOW_RANGE, v)),
                v -> h.graphics().isOverridden(Setting.HIGH_VISUAL_LOCAL_SHADOW_RANGE)
                        ? v + (h.chinese() ? " 格" : " blocks") : follow(h),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_LOCAL_SHADOW_RANGE),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_LOCAL_SHADOW_RANGE, FOLLOW)),
                () -> isNativeVsmActive(h) ? txt(h, "VSM 原生模式下不限制局部光源阴影距离", "Uncapped in Native VSM mode") : null,
                () -> {
                    String raw = h.effective().get("HighVisualLocalShadowRange");
                    if (raw == null) return null;
                    return "0".equals(raw) ? txt(h, "无限制", "Uncapped") : raw + (h.chinese() ? " 格" : " blocks");
                }));

        list.add(cycle("contact_shadows", Category.LIGHTING, g2Zh, g2En,
                "近景接触阴影", "Contact Shadows",
                Platform.isMac() ? "为草丛、台阶、栅栏等补足近距离阴影。手动选择的五档画质均默认开启。"
                        : "为草丛、台阶、栅栏与细小方块边缘补足近距离屏幕空间阴影，显著增强地面立体层次（性能档默认关闭，其余档位开启）。",
                Platform.isMac() ? "Adds screen-space shadows to grass, steps and fences. Enabled by default on all five manually selected presets."
                        : "Adds crisp screen-space micro-shadows for grass, steps, fences, and small block details (off on Performance, on for Balanced and above).",
                "contact shadow micro detail 接触阴影 细节 立体",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.CONTACT_SHADOWS), Setting.CONTACT_SHADOWS.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.CONTACT_SHADOWS),
                v -> h.saveGraphics(Map.of(Setting.CONTACT_SHADOWS, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.CONTACT_SHADOWS),
                () -> h.saveGraphics(Map.of(Setting.CONTACT_SHADOWS, FOLLOW)),
                () -> null,
                () -> {
                    String raw = h.effective().get("mcue.Shadows.ContactLength");
                    if (raw == null) return null;
                    return raw.startsWith("0") ? off(h) : on(h) + " (" + raw + " cm)";
                }));

        list.add(cycle("sun_shadow_smooth", Category.LIGHTING, g2Zh, g2En,
                "日影移动平滑度", "Sun Shadow Movement",
                "节能步进会量化太阳角度以缓存阴影页并减少抖动；完全连续则每帧实时更新日影角度，日出日落丝滑无跳格。",
                "Stepped quantizes sun angle to stabilize/cache shadows; Continuous moves sun shadows smoothly every frame.",
                "sun angle step smooth vsm csm cache 日影 平滑 跳动",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.SUN_SHADOW_SMOOTH), Setting.SUN_SHADOW_SMOOTH.effectiveKey,
                List.of(FOLLOW, 0, 1),
                () -> h.graphics().get(Setting.SUN_SHADOW_SMOOTH),
                v -> h.saveGraphics(Map.of(Setting.SUN_SHADOW_SMOOTH, v)),
                v -> v == FOLLOW ? follow(h) : v == 1 ? txt(h, "完全连续", "Continuous") : txt(h, "节能步进", "Cached Step"),
                () -> h.graphics().isOverridden(Setting.SUN_SHADOW_SMOOTH),
                () -> h.saveGraphics(Map.of(Setting.SUN_SHADOW_SMOOTH, FOLLOW)),
                () -> null,
                () -> {
                    String raw = h.effective().get("SunShadowSmooth");
                    return raw == null ? null : ("1".equals(raw) ? txt(h, "完全连续", "Continuous") : txt(h, "节能步进", "Cached Step"));
                }));

        String gLumenZh = "Lumen 与反射详细配置", gLumenEn = "Lumen & Reflection Details";
        list.add(cycle("lumen_probe_downsample", Category.LIGHTING, gLumenZh, gLumenEn,
                "ScreenProbe 降采样因子", "ScreenProbe Downsample Factor",
                "控制 Lumen 屏幕探针间距（均衡 48 / 高 32 / 极高 16 / 电影级 8）。越小探针越密集、小缝隙间接光越准，但 GPU 负载急剧上升。",
                "Controls Lumen screen probe spacing (Balanced 48, High 32, Ultra 16, Cinematic 8). Lower values improve fine indirect lighting detail at higher GPU cost.",
                "lumen screen probe gather downsample gi 探针 降采样 间接光",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_PROBE_DOWNSAMPLE), Setting.HIGH_VISUAL_PROBE_DOWNSAMPLE.effectiveKey,
                List.of(FOLLOW, 8, 16, 24, 32, 48, 64),
                () -> h.graphics().get(Setting.HIGH_VISUAL_PROBE_DOWNSAMPLE),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_PROBE_DOWNSAMPLE, v)),
                v -> v == FOLLOW ? follow(h) : v + " px",
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_PROBE_DOWNSAMPLE),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_PROBE_DOWNSAMPLE, FOLLOW)),
                () -> !isLumenGiActive(h) ? txt(h, "需开启 Lumen 全局光照", "Requires Lumen GI enabled") : null,
                () -> h.effective().get("r.Lumen.ScreenProbeGather.DownsampleFactor")));

        list.add(cycle("lumen_probe_integrate_downsample", Category.LIGHTING, gLumenZh, gLumenEn,
                "ScreenProbe 积分降采样", "ScreenProbe Integrate Downsample",
                "控制 Lumen 探针积分与近场 AO 的分辨率倍率（1=全分辨率，极高/电影级默认；2=半分辨率，均衡/高默认）。",
                "Integration and short-range AO resolution divisor for ScreenProbeGather (1=full-res on Ultra/Cinematic, 2=half-res on Balanced/High).",
                "lumen screen probe integrate ao downsample 积分 降采样",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_PROBE_INTEGRATE_DOWNSAMPLE), Setting.HIGH_VISUAL_PROBE_INTEGRATE_DOWNSAMPLE.effectiveKey,
                List.of(FOLLOW, 1, 2),
                () -> h.graphics().get(Setting.HIGH_VISUAL_PROBE_INTEGRATE_DOWNSAMPLE),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_PROBE_INTEGRATE_DOWNSAMPLE, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 1 -> txt(h, "1×（全分辨率）", "1x (Full-Res)");
                    default -> txt(h, "2×（半分辨率）", "2x (Half-Res)");
                },
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_PROBE_INTEGRATE_DOWNSAMPLE),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_PROBE_INTEGRATE_DOWNSAMPLE, FOLLOW)),
                () -> !isLumenGiActive(h) ? txt(h, "需开启 Lumen 全局光照", "Requires Lumen GI enabled") : null,
                () -> h.effective().get("r.Lumen.ScreenProbeGather.IntegrateDownsampleFactor")));

        list.add(cycle("lumen_probe_trace_res", Category.LIGHTING, gLumenZh, gLumenEn,
                "ScreenProbe 追踪分辨率", "ScreenProbe Tracing Resolution",
                "每个屏幕探针的八面体方向追踪分辨率（均衡 4×4 / 高与极高 8×8 / 电影级 16×16）。",
                "Octahedron tracing resolution per screen probe (Balanced 4x4, High/Ultra 8x8, Cinematic 16x16).",
                "lumen probe tracing octahedron resolution 八面体 追踪 分辨率",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_PROBE_TRACE_RESOLUTION), Setting.HIGH_VISUAL_PROBE_TRACE_RESOLUTION.effectiveKey,
                List.of(FOLLOW, 4, 8, 16),
                () -> h.graphics().get(Setting.HIGH_VISUAL_PROBE_TRACE_RESOLUTION),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_PROBE_TRACE_RESOLUTION, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 4 -> txt(h, "4×4（高速）", "4x4 (Fast)");
                    case 8 -> txt(h, "8×8（精细）", "8x8 (Detailed)");
                    default -> txt(h, "16×16（电影级）", "16x16 (Cinematic)");
                },
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_PROBE_TRACE_RESOLUTION),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_PROBE_TRACE_RESOLUTION, FOLLOW)),
                () -> !isLumenGiActive(h) ? txt(h, "需开启 Lumen 全局光照", "Requires Lumen GI enabled") : null,
                () -> h.effective().get("r.Lumen.ScreenProbeGather.TracingOctahedronResolution")));

        list.add(slider("lumen_radiance_budget", Category.LIGHTING, gLumenZh, gLumenEn,
                "Radiance Cache 探针预算", "Radiance Cache Probe Budget",
                "每帧更新世界空间辐射度缓存 (Radiance Cache) 的探针追踪预算（16–350；均衡 32 / 高 56 / 极高 150 / 电影级 350）。",
                "Per-frame world-space Radiance Cache probe trace budget (16-350; Balanced 32, High 56, Ultra 150, Cinematic 350).",
                "lumen radiance cache budget probes 辐射度 缓存 探针 预算",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false, false,
                Set.of(Setting.HIGH_VISUAL_RADIANCE_BUDGET), Setting.HIGH_VISUAL_RADIANCE_BUDGET.effectiveKey,
                16, 350, 8,
                () -> h.graphics().getOrDefault(Setting.HIGH_VISUAL_RADIANCE_BUDGET, effectiveInt(h, "r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget", 56)),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_RADIANCE_BUDGET, v)),
                v -> h.graphics().isOverridden(Setting.HIGH_VISUAL_RADIANCE_BUDGET)
                        ? Integer.toString(v) : follow(h),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_RADIANCE_BUDGET),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_RADIANCE_BUDGET, FOLLOW)),
                () -> !isLumenGiActive(h) ? txt(h, "需开启 Lumen 全局光照", "Requires Lumen GI enabled") : null,
                () -> h.effective().get("r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget")));

        list.add(cycle("lumen_radiance_probe_res", Category.LIGHTING, gLumenZh, gLumenEn,
                "Radiance Cache 探针分辨率", "Radiance Cache Probe Resolution",
                "每个 Radiance Cache 探针的纹理分辨率（均衡/高默认 16×16，极高/电影级默认 32×32）。",
                "Resolution of each Radiance Cache probe (16x16 on Balanced/High, 32x32 on Ultra/Cinematic).",
                "lumen radiance cache probe resolution 辐射度 探针 分辨率",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_RADIANCE_PROBE_RESOLUTION), Setting.HIGH_VISUAL_RADIANCE_PROBE_RESOLUTION.effectiveKey,
                List.of(FOLLOW, 16, 32),
                () -> h.graphics().get(Setting.HIGH_VISUAL_RADIANCE_PROBE_RESOLUTION),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_RADIANCE_PROBE_RESOLUTION, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 16 -> "16×16";
                    default -> "32×32";
                },
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_RADIANCE_PROBE_RESOLUTION),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_RADIANCE_PROBE_RESOLUTION, FOLLOW)),
                () -> !isLumenGiActive(h) ? txt(h, "需开启 Lumen 全局光照", "Requires Lumen GI enabled") : null,
                () -> h.effective().get("r.Lumen.ScreenProbeGather.RadianceCache.ProbeResolution")));

        list.add(cycle("lumen_refl_downsample", Category.LIGHTING, gLumenZh, gLumenEn,
                "Lumen 反射降采样", "Lumen Reflection Downsample",
                "直接控制 Lumen 反射的分辨率倍率（极高/电影级默认 1× 全分辨率，均衡/高默认 2× 半分辨率）。",
                "Direct resolution divisor for Lumen reflections (1x full-res on Ultra/Cinematic, 2x half-res on Balanced/High).",
                "lumen reflection downsample half full res 反射 降采样 全分辨率 半分辨率",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_REFLECTION_DOWNSAMPLE), Setting.HIGH_VISUAL_REFLECTION_DOWNSAMPLE.effectiveKey,
                List.of(FOLLOW, 1, 2),
                () -> h.graphics().get(Setting.HIGH_VISUAL_REFLECTION_DOWNSAMPLE),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_REFLECTION_DOWNSAMPLE, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 1 -> txt(h, "1×（全分辨率）", "1x (Full-Res)");
                    default -> txt(h, "2×（半分辨率）", "2x (Half-Res)");
                },
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_REFLECTION_DOWNSAMPLE),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_REFLECTION_DOWNSAMPLE, FOLLOW)),
                () -> !isLumenReflectionsActive(h) ? txt(h, "需开启 Lumen 反射", "Requires Lumen reflections") : null,
                () -> h.effective().get("r.Lumen.Reflections.DownsampleFactor")));

        list.add(cycle("lumen_refl_hit_fallback", Category.LIGHTING, gLumenZh, gLumenEn,
                "硬件反射命中点着色回退", "Reflection Hit Lighting Fallback",
                "当硬件光追反射射线命中无 Surface Cache 缓存的表面时，直接评估完整材质光照（高及以上默认开启）。",
                "Evaluates material hit lighting when hardware reflection rays miss cached surface lighting (on for High and above).",
                "lumen reflection hit lighting fallback 反射 命中点 回退 着色",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_REFLECTION_HIT_FALLBACK), Setting.HIGH_VISUAL_REFLECTION_HIT_FALLBACK.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.HIGH_VISUAL_REFLECTION_HIT_FALLBACK),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_REFLECTION_HIT_FALLBACK, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_REFLECTION_HIT_FALLBACK),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_REFLECTION_HIT_FALLBACK, FOLLOW)),
                () -> !isHardwareReflectionsActive(h) ? txt(h, "需开启 Lumen 硬件光追反射", "Requires Lumen hardware reflections") : null,
                () -> reportRawOnOff(h, "r.Lumen.Reflections.HardwareRayTracing.HitLighting")));

        list.add(slider("exp_refl_bounces", Category.LIGHTING, gLumenZh, gLumenEn,
                "硬件反射最大反弹次数", "Reflection Max Bounces",
                "Lumen 硬件命中点反射的递归反弹上限（1–8；高 1 / 极高 2 / 电影级 4）。",
                "Max bounces for Lumen hardware reflections (1-8; High 1, Ultra 2, Cinematic 4).",
                "reflection bounces lumen rt 反射 反弹",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false, false,
                Set.of(Setting.REFLECTION_BOUNCES), Setting.REFLECTION_BOUNCES.effectiveKey,
                1, 8, 1,
                () -> h.graphics().getOrDefault(Setting.REFLECTION_BOUNCES, effectiveInt(h, "r.Lumen.Reflections.MaxBounces", 1)),
                v -> h.saveGraphics(Map.of(Setting.REFLECTION_BOUNCES, v)),
                v -> h.graphics().isOverridden(Setting.REFLECTION_BOUNCES) ? Integer.toString(v) : follow(h),
                () -> h.graphics().isOverridden(Setting.REFLECTION_BOUNCES),
                () -> h.saveGraphics(Map.of(Setting.REFLECTION_BOUNCES, FOLLOW)),
                () -> !isHardwareReflectionsActive(h) ? txt(h, "需开启 Lumen 硬件光追反射", "Requires Lumen hardware reflections") : null,
                () -> h.effective().get("r.Lumen.Reflections.MaxBounces")));

        list.add(slider("exp_refl_roughness", Category.LIGHTING, gLumenZh, gLumenEn,
                "反射粗糙度追踪上限", "Reflection Max Roughness",
                "Lumen 和体素 DDA 只对低于此阈值的表面追踪反射。均衡 20%，高 30%，极高 45%，电影级 75%。",
                "Lumen and voxel DDA trace reflections below this roughness (Balanced 20%, High 30%, Ultra 45%, Cinematic 75%).",
                "roughness trace voxel dda lumen reflection 粗糙度 反射",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false, false,
                Set.of(Setting.REFLECTION_ROUGHNESS), Setting.REFLECTION_ROUGHNESS.effectiveKey,
                0, 100, 5,
                () -> h.graphics().getOrDefault(Setting.REFLECTION_ROUGHNESS, 30),
                v -> h.saveGraphics(Map.of(Setting.REFLECTION_ROUGHNESS, v)),
                v -> h.graphics().isOverridden(Setting.REFLECTION_ROUGHNESS) ? v + "%" : follow(h),
                () -> h.graphics().isOverridden(Setting.REFLECTION_ROUGHNESS),
                () -> h.saveGraphics(Map.of(Setting.REFLECTION_ROUGHNESS, FOLLOW)),
                () -> !isLumenReflectionsActive(h) && !(isVoxelGiActive(h) && h.graphics().get(Setting.HARDWARE_REFLECTIONS) != 0)
                        ? txt(h, "需开启光追反射", "Requires traced reflections") : null,
                () -> reportPercentFloat(h, isVoxelGiActive(h) ? "VoxelRoughness" : "r.Lumen.Reflections.MaxRoughnessToTrace")));

        list.add(cycle("exp_refl_screen_traces", Category.LIGHTING, gLumenZh, gLumenEn,
                "反射屏幕空间追踪", "Reflection Screen Traces",
                "允许 Lumen 反射优先采样屏幕中已有颜色以提速并保留清晰的体积云倒影；关闭后完全由光线追踪与天光贴图计算。",
                "Lets Lumen reflections start with on-screen traces for speed and crisp cloud reflections before falling back to ray tracing.",
                "screen traces lumen reflection 屏幕追踪",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.REFLECTION_SCREEN_TRACES), Setting.REFLECTION_SCREEN_TRACES.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.REFLECTION_SCREEN_TRACES),
                v -> h.saveGraphics(Map.of(Setting.REFLECTION_SCREEN_TRACES, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.REFLECTION_SCREEN_TRACES),
                () -> h.saveGraphics(Map.of(Setting.REFLECTION_SCREEN_TRACES, FOLLOW)),
                () -> !isLumenReflectionsActive(h) ? txt(h, "需开启 Lumen 反射", "Requires Lumen reflections") : null,
                () -> reportRawOnOff(h, "r.Lumen.Reflections.ScreenTraces")));

        list.add(cycle("lumen_refl_async", Category.LIGHTING, gLumenZh, gLumenEn,
                "Lumen 反射异步计算", "Lumen Reflections Async Compute",
                "在独立异步计算队列上运行 Lumen 反射（默认关闭；部分显卡开启可改善并行效率，但可能增加峰值显存带宽竞争）。",
                "Runs Lumen reflections on the async compute queue (off by default).",
                "lumen reflection async compute 异步 计算 反射",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_REFLECTION_ASYNC), Setting.HIGH_VISUAL_REFLECTION_ASYNC.effectiveKey,
                List.of(FOLLOW, 0, 1),
                () -> h.graphics().get(Setting.HIGH_VISUAL_REFLECTION_ASYNC),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_REFLECTION_ASYNC, v)),
                v -> v == FOLLOW ? txt(h, "默认（关）", "Default (Off)") : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_REFLECTION_ASYNC),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_REFLECTION_ASYNC, FOLLOW)),
                () -> !isLumenReflectionsActive(h) ? txt(h, "需开启 Lumen 反射", "Requires Lumen reflections") : null,
                () -> reportRawOnOff(h, "r.Lumen.Reflections.AsyncCompute")));

        list.add(cycle("water_refl_downsample", Category.LIGHTING, gLumenZh, gLumenEn,
                "水面单层反射降采样", "Single-Layer Water Reflection Downsample",
                Platform.isMac() ? "控制水面反射分辨率。均衡默认 2× 半分辨率，手动选择性能档或高及以上默认 1× 全分辨率。"
                        : "控制单层水体反射通道的分辨率倍率（高及以上默认 1× 全分辨率；性能/均衡默认 2× 半分辨率）。",
                Platform.isMac() ? "Water reflections use half resolution (2×) on Balanced and full resolution (1×) on manually selected Performance and High or above."
                        : "Resolution divisor for single-layer water reflections (1x on High+, 2x on Performance/Balanced).",
                "water single layer reflection downsample 水面 反射 降采样",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_WATER_REFLECTION_DOWNSAMPLE), Setting.HIGH_VISUAL_WATER_REFLECTION_DOWNSAMPLE.effectiveKey,
                List.of(FOLLOW, 1, 2),
                () -> h.graphics().get(Setting.HIGH_VISUAL_WATER_REFLECTION_DOWNSAMPLE),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_WATER_REFLECTION_DOWNSAMPLE, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 1 -> txt(h, "1×（全分辨率）", "1x (Full-Res)");
                    default -> txt(h, "2×（半分辨率）", "2x (Half-Res)");
                },
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_WATER_REFLECTION_DOWNSAMPLE),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_WATER_REFLECTION_DOWNSAMPLE, FOLLOW)),
                () -> null,
                () -> h.effective().get("r.Water.SingleLayer.Reflection.DownsampleFactor")));

        list.add(cycle("water_refl_checkerboard", Category.LIGHTING, gLumenZh, gLumenEn,
                "水面反射棋盘格降采样", "Water Reflection Checkerboard",
                Platform.isMac() ? "使用棋盘格交错降采样降低水面反射开销。均衡默认开启，手动选择性能档或高及以上默认关闭。"
                        : "启用单层水面反射棋盘格交错降采样以进一步降低水体反射开销（性能/均衡默认开启，高及以上关闭）。",
                Platform.isMac() ? "Checkerboard downsampling reduces the cost of water reflections. On for Balanced, off for manually selected Performance and High or above."
                        : "Enables checkerboard downsampling for single-layer water reflections (on for Performance/Balanced, off for High+).",
                "water reflection checkerboard downsample 水面 反射 棋盘格",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_WATER_REFLECTION_CHECKERBOARD), Setting.HIGH_VISUAL_WATER_REFLECTION_CHECKERBOARD.effectiveKey,
                List.of(FOLLOW, 0, 1),
                () -> h.graphics().get(Setting.HIGH_VISUAL_WATER_REFLECTION_CHECKERBOARD),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_WATER_REFLECTION_CHECKERBOARD, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_WATER_REFLECTION_CHECKERBOARD),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_WATER_REFLECTION_CHECKERBOARD, FOLLOW)),
                () -> null,
                () -> reportRawOnOff(h, "r.Water.SingleLayer.Reflection.DownsampleCheckerboard")));

        list.add(cycle("water_refl_denoising", Category.LIGHTING, gLumenZh, gLumenEn,
                "水面反射时域降噪", "Water Reflection Denoising",
                "减少水面反射中的颗粒和闪烁。默认跟随「水面平滑」，也可以单独开关。",
                "Reduces speckle and shimmer in water reflections. Follows Water Surface Smoothing unless overridden here.",
                "water reflection denoising temporal slw 水面 反射 降噪 时域",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.HIGH_VISUAL_WATER_REFLECTION_DENOISING), Setting.HIGH_VISUAL_WATER_REFLECTION_DENOISING.effectiveKey,
                List.of(FOLLOW, 0, 1),
                () -> h.graphics().get(Setting.HIGH_VISUAL_WATER_REFLECTION_DENOISING),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_WATER_REFLECTION_DENOISING, v)),
                v -> v == FOLLOW ? txt(h, "跟随水面平滑", "Follow Water Smoothing") : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_WATER_REFLECTION_DENOISING),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_WATER_REFLECTION_DENOISING, FOLLOW)),
                () -> null,
                () -> reportRawOnOff(h, "r.Water.SingleLayer.Reflection.Denoising")));

        String g3Zh = "方块动态光源", g3En = "Block Point Lights";
        list.add(cycle("block_lights_tier", Category.LIGHTING, g3Zh, g3En,
                "动态光源数量与质量", "Dynamic Block Lights",
                "控制火把、灯笼、岩浆、海晶灯等发光方块产生真实动态点光源的数量上限。自动匹配当前硬件 MegaLights 或延迟光照路径。",
                "Controls how many nearby torches, lanterns, lava, and glowstone cast real dynamic lights across MegaLights or deferred paths.",
                "torch lantern lava megalights point light budget 火把 灯笼 点光源 岩浆",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.MEGA_LIGHT_BUDGET, Setting.FALLBACK_LIGHT_BUDGET, Setting.MEGA_LIGHT_SAMPLES), null,
                List.of(FOLLOW, 0, 1, 2, 3, 4),
                () -> inferBlockLightTier(h),
                v -> applyBlockLightTier(h, v),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 0 -> off(h);
                    case 1 -> txt(h, "低", "Low");
                    case 2 -> txt(h, "中", "Medium");
                    case 3 -> txt(h, "高", "High");
                    default -> txt(h, "极高", "Ultra");
                },
                () -> h.graphics().isOverridden(Setting.MEGA_LIGHT_BUDGET)
                        || h.graphics().isOverridden(Setting.FALLBACK_LIGHT_BUDGET),
                () -> h.saveGraphics(Map.of(
                        Setting.MEGA_LIGHT_BUDGET, FOLLOW,
                        Setting.FALLBACK_LIGHT_BUDGET, FOLLOW,
                        Setting.MEGA_LIGHT_SAMPLES, FOLLOW)),
                () -> null,
                () -> {
                    if (h.effective().isEmpty()) return null;
                    boolean mega = "1".equals(h.effective().get("MegaLights"));
                    return mega
                            ? "MegaLights: " + h.effective().getOrDefault("mcue.PointLights.Max", "-")
                            : txt(h, "延迟光源: ", "Deferred: ") + h.effective().getOrDefault("mcue.PointLights.FallbackMax", "-");
                }));

        list.add(cycle("megalights", Category.LIGHTING, g3Zh, g3En,
                "MegaLights 多光源", "MegaLights",
                "硬件路径使用光追阴影。支持的软件路径需手动开启，方块灯预算上限 256，薄墙可能漏光。",
                "Hardware ray shadows or opt-in distance-field shadows on supported platforms. Software caps block lights at 256 and can leak through thin walls.",
                "megalights hardware point lights 多光源 硬件点光",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.MEGA_LIGHTS), Setting.MEGA_LIGHTS.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.MEGA_LIGHTS),
                v -> h.saveGraphics(Map.of(Setting.MEGA_LIGHTS, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.MEGA_LIGHTS),
                () -> h.saveGraphics(Map.of(Setting.MEGA_LIGHTS, FOLLOW)),
                () -> isHardwareRtActive(h) || (isSoftwarePath(h) && "1".equals(h.effective().get("SoftwareMegaAvailable")))
                        ? null : txt(h, "需要支持 MegaLights 的着色器平台和光追路径", "Requires MegaLights shader support and tracing"),
                () -> reportRawOnOff(h, "MegaLights")));

        list.add(cycle("lighting_lod", Category.LIGHTING, g3Zh, g3En,
                "方块光照距离分级", "Block Light LOD",
                Platform.isMac() ? "分距离使用独立灯、聚合灯和 Minecraft 方块光补光。手动选择性能档时默认关闭，其余默认开启。"
                        : "分距离使用独立灯、聚合灯和 Minecraft 方块光补光。默认开启。",
                Platform.isMac() ? "Uses individual lights, clustered lights and Minecraft light fill at different distances. Enabled by default except when you select Performance."
                        : "Uses individual lights, clustered lights, and Minecraft light fill at different distances. On by default.",
                "lighting lod clustered lights distance lighting 方块光照 光照分级 远景 聚合灯",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.LIGHTING_LOD), Setting.LIGHTING_LOD.effectiveKey, List.of(0, 1),
                () -> h.graphics().getOrDefault(Setting.LIGHTING_LOD, macPerformance(h) ? 0 : BridgeGraphicsSettings.DEFAULT_LIGHTING_LOD),
                v -> h.saveGraphics(Map.of(Setting.LIGHTING_LOD, v)),
                v -> onOff(h, v),
                () -> h.graphics().isOverridden(Setting.LIGHTING_LOD),
                () -> h.saveGraphics(Map.of(Setting.LIGHTING_LOD, FOLLOW)),
                () -> null, () -> reportRawOnOff(h, Setting.LIGHTING_LOD.effectiveKey)));

        list.add(slider("block_light_intensity", Category.LIGHTING, g3Zh, g3En,
                "方块光照与自发光亮度", "Block Light & Emissive Strength",
                "调节火把、灯笼、岩浆、荧石等发光方块的实际照度与表面自发光亮度（25%–250%，默认 100%）。",
                "Adjusts illumination and surface glow of torches, lanterns, lava, and emissive blocks (25%-250%).",
                "torch glow emissive brightness lantern 火把 亮度 发光 岩浆",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.BLOCK_LIGHT_INTENSITY), Setting.BLOCK_LIGHT_INTENSITY.effectiveKey,
                25, 250, 5,
                () -> h.graphics().getOrDefault(Setting.BLOCK_LIGHT_INTENSITY, 100),
                v -> h.saveGraphics(Map.of(Setting.BLOCK_LIGHT_INTENSITY, v)),
                v -> v + "%",
                () -> h.graphics().isOverridden(Setting.BLOCK_LIGHT_INTENSITY),
                () -> h.saveGraphics(Map.of(Setting.BLOCK_LIGHT_INTENSITY, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "BlockLightIntensity")));

        list.add(slider("colored_light_strength", Category.LIGHTING, g3Zh, g3En,
                "彩色光色彩强度", "Colored Light Color Strength",
                "调节纯光栅模式下染色玻璃太阳光投影、彩色体积光束、1 格彩色方块光、3D 彩色漫反射环境光与 3D 彩色体积雾的色彩浓度（0%–250%，默认 100%，0% 为中性白光）。",
                "Adjusts chromatic intensity of stained-glass sunlight projection, colored volumetric sun beams, 1-block colored floodfill light, 3D colored diffuse bounce, and 3D LPV fog in pure raster mode (0%-250%, default 100%).",
                "colored light stained glass tint chroma saturation strength sun beam 彩色光 染色玻璃 彩光 色彩强度 饱和度",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.COLORED_LIGHT_STRENGTH), Setting.COLORED_LIGHT_STRENGTH.effectiveKey,
                0, 250, 5,
                () -> h.graphics().getOrDefault(Setting.COLORED_LIGHT_STRENGTH, 100),
                v -> h.saveGraphics(Map.of(Setting.COLORED_LIGHT_STRENGTH, v)),
                v -> v == 0 ? txt(h, "0%（中性）", "0% (Neutral)") : v + "%",
                () -> h.graphics().isOverridden(Setting.COLORED_LIGHT_STRENGTH),
                () -> h.saveGraphics(Map.of(Setting.COLORED_LIGHT_STRENGTH, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "ColoredLightStrength")));

        String g4Zh = "实验性光照特性", g4En = "Experimental Lighting";
        list.add(cycle("experimental_glass_lighting", Category.LIGHTING, g4Zh, g4En,
                "染色玻璃透光（实验性）", "Stained Glass Light Filter (Experimental)",
                "性能、均衡、高和纯光栅高默认用轻量模式投射单层彩窗的阳光。极高和电影级默认用物理模式，按玻璃厚度过滤光照和视野。手动选择增强可为部分近灯投色。手动选择跨档保留，不支持投影时沿用原透光路径。",
                "Performance, Balanced, High and Raster High use Lightweight for single-layer sunlight. Ultra and Cinematic use Physical to filter light and the view by glass thickness. Choose Enhanced to tint selected nearby lights. Overrides persist across presets. Unsupported renderers use the original filter.",
                "glass stained colored light filter lightweight enhanced physical experimental 玻璃 染色玻璃 彩光 透光 轻量 增强 物理 实验",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.GLASS_LIGHTING), Setting.GLASS_LIGHTING.effectiveKey,
                List.of(FOLLOW, 0, 2, 3, 1),
                () -> h.graphics().get(Setting.GLASS_LIGHTING),
                v -> h.saveGraphics(Map.of(Setting.GLASS_LIGHTING, v)),
                v -> glassModeLabel(h, v),
                () -> h.graphics().isOverridden(Setting.GLASS_LIGHTING),
                () -> h.saveGraphics(Map.of(Setting.GLASS_LIGHTING, FOLLOW)),
                () -> null,
                () -> {
                    int mode = effectiveInt(h, Setting.GLASS_LIGHTING.effectiveKey, FOLLOW);
                    if (mode == FOLLOW) return null;
                    if (mode == 1 && "0".equals(h.effective().get("GlassProjectionAvailable"))
                            && h.graphics().get(Setting.GLASS_LIGHTING) >= 2) {
                        return txt(h, "原透光路径（不支持彩窗投影）", "Original filter (projection unavailable)");
                    }
                    return glassModeLabel(h, mode);
                }));
    }

    private static String glassModeLabel(Host h, int mode) {
        return switch (mode) {
            case FOLLOW -> follow(h);
            case 0 -> off(h);
            case 1 -> txt(h, "物理", "Physical");
            case 2 -> txt(h, "轻量", "Lightweight");
            case 3 -> txt(h, "增强", "Enhanced");
            default -> Integer.toString(mode);
        };
    }

    // -------------------------------------------------------------------------
    // 3. SKY & WEATHER
    // -------------------------------------------------------------------------
    private static void addSky(List<OptionEntry> list, Host h) {
        String g1Zh = "体积云", g1En = "Volumetric Clouds";
        list.add(externalSkyToggle(h, Setting.CLOUD_BACKEND, g1Zh, g1En,
                "UDS 体积云", "UDS Volumetric Clouds",
                "开启后请求使用 Ultra Dynamic Sky 的体积云。缺少兼容的本地资产时使用内置体积云。",
                "Requests Ultra Dynamic Sky volumetric clouds. Falls back to built-in clouds if compatible local assets are unavailable.",
                "uds ultra dynamic sky cloud backend 体积云 云渲染", Impact.HIGH));
        list.add(cycle("cloud_quality", Category.SKY, g1Zh, g1En,
                "体积云采样比例", "Volumetric Cloud Sample Scale",
                "体积云固定使用 Mode 3 全分辨率。手动选择比例会固定采样预算。自适应时显示当前视线与自阴影的采样上限。关闭后使用轻量云层。",
                "Clouds use full-resolution Mode 3. Choosing a percentage pins the sample budget. Adaptive mode shows current view and self-shadow sample caps. Off uses lightweight sky-dome clouds.",
                "cloud volumetric sky 体积云 云 云层 性能",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.CLOUD_SCALE, Setting.CLOUD_RENDER_MODE), Setting.CLOUD_SCALE.effectiveKey,
                List.of(FOLLOW, 0, 35, 65, 100),
                () -> {
                    int s = h.graphics().get(Setting.CLOUD_SCALE);
                    if (s == FOLLOW || s == 0 || s == 35 || s == 65 || s == 100) return s;
                    return s < 50 ? 35 : (s < 85 ? 65 : 100);
                },
                v -> h.saveGraphics(Map.of(Setting.CLOUD_SCALE, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 0 -> off(h);
                    case 35 -> txt(h, "低 (35%)", "Low (35%)");
                    case 65 -> txt(h, "中 (65%)", "Medium (65%)");
                    default -> txt(h, "高 (100%)", "High (100%)");
                },
                () -> h.graphics().isOverridden(Setting.CLOUD_SCALE),
                () -> h.saveGraphics(Map.of(Setting.CLOUD_SCALE, FOLLOW, Setting.CLOUD_RENDER_MODE, FOLLOW)),
                () -> null,
                () -> {
                    if ("0".equals(h.effective().get("r.VolumetricCloud"))) return off(h);
                    if ("1".equals(h.effective().get("CloudAdaptive"))) {
                        String view = h.effective().get("r.VolumetricCloud.ViewRaySampleMaxCount");
                        String shadow = h.effective().get("r.VolumetricCloud.Shadow.ViewRaySampleMaxCount");
                        if (view != null && shadow != null) return txt(h, "自适应 ", "Adaptive ") + view + " / " + shadow;
                    }
                    return reportPercentFloat(h, "CloudSamples");
                }));

        list.add(action("restore_cloud_sampling", Category.SKY, g1Zh, g1En,
                "恢复预设云采样", "Restore Preset Cloud Sampling",
                "恢复预设采样比例，保持 Mode 3。均衡、高、纯光栅高和极高的内置云将自动调节采样，Mac 还支持电影级和手选性能档。保留云量、云层数、云影和局部低云偏好。",
                "Restore preset sampling without changing Mode 3. Built-in clouds adapt on Balanced, High, Raster High and Ultra, plus Cinematic and manually selected Performance on Mac. Keeps coverage, layers, shadows and low clouds.",
                "cloud adaptive reset automatic 自动 自适应 跟随画质档 帧率",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.ACTION, false,
                () -> {
                    try {
                        h.graphics().restoreCloudSampling();
                        h.notifyInfo("云采样已跟随画质档", "Cloud sampling now follows the preset");
                        h.rebuildList();
                    } catch (IOException e) {
                        h.notifyError("无法恢复预设云采样", "Could not restore preset cloud sampling", e);
                    }
                }, () -> {
                    if (isCloudsDisabled(h)) return txt(h, "体积云已关闭", "Volumetric clouds disabled");
                    if (h.graphics().isOverridden(Setting.CLOUD_SCALE))
                        return null;
                    return txt(h, "已跟随画质档", "Already using preset sampling");
                }));

        list.add(cycle("local_clouds", Category.SKY, g1Zh, g1En,
                "局部低云", "Local Low Clouds",
                "在山坡和潮湿区域生成能飞入的碎云。需要内置体积云和体积雾。晴天无湿区时不会铺满天空。",
                "Fly through patches of low cloud on slopes and in moist areas. Requires built-in volumetric clouds and volumetric fog.",
                "local cloud valley fog mist 低云 山雾 穿云 局部",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.LOCAL_CLOUDS), Setting.LOCAL_CLOUDS.effectiveKey, List.of(1, 0),
                () -> h.graphics().getOrDefault(Setting.LOCAL_CLOUDS, 1),
                v -> h.saveGraphics(Map.of(Setting.LOCAL_CLOUDS, v)), v -> onOff(h, v),
                () -> h.graphics().isOverridden(Setting.LOCAL_CLOUDS),
                () -> h.saveGraphics(Map.of(Setting.LOCAL_CLOUDS, FOLLOW)),
                () -> {
                    if (isCloudsDisabled(h)) return txt(h, "体积云已关闭", "Volumetric clouds disabled");
                    if ("0".equals(h.effective().get("mcue.Clouds.ScaleMode")))
                        return txt(h, "调试模式已停用低云", "Disabled by the cloud test mode");
                    return "0".equals(h.effective().get("r.VolumetricFog"))
                            ? txt(h, "需要开启体积雾", "Requires volumetric fog") : null;
                }, () -> reportRawOnOff(h, Setting.LOCAL_CLOUDS.effectiveKey)));
        list.add(cycle("cloud_layers", Category.SKY, g1Zh, g1En,
                "云层结构", "Cloud Layer Structure",
                "一层显示主云，两层加高积云，三层再加卷云。雷雨时积雨云保持完整，局部低云单独控制。",
                "One layer shows the main deck, two add altocumulus, three include cirrus. Storm towers remain intact. Low clouds have a separate control.",
                "cirrus cumulus mid layer cloud 卷云 积云 三层云 云层",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.CLOUD_LAYERS), Setting.CLOUD_LAYERS.effectiveKey,
                List.of(FOLLOW, 1, 2, 3),
                () -> h.graphics().get(Setting.CLOUD_LAYERS),
                v -> h.saveGraphics(Map.of(Setting.CLOUD_LAYERS, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 1 -> txt(h, "主云", "Main deck");
                    case 2 -> txt(h, "主云 + 高积云", "Main + altocumulus");
                    default -> txt(h, "主云 + 高积云 + 卷云", "Main + altocumulus + cirrus");
                },
                () -> h.graphics().isOverridden(Setting.CLOUD_LAYERS),
                () -> h.saveGraphics(Map.of(Setting.CLOUD_LAYERS, FOLLOW)),
                () -> isCloudsDisabled(h) ? txt(h, "体积云已关闭", "Volumetric clouds disabled") : null,
                () -> {
                    String raw = h.effective().get("CloudLayers");
                    if ("1".equals(raw)) return txt(h, "主云", "Main deck");
                    if ("2".equals(raw)) return txt(h, "主云 + 高积云", "Main + altocumulus");
                    if ("3".equals(raw)) return txt(h, "主云 + 高积云 + 卷云", "Main + altocumulus + cirrus");
                    return raw;
                }));

        list.add(cycle("cloud_shadows", Category.SKY, g1Zh, g1En,
                "云层地面阴影", "Cloud Shadows on Terrain",
                "让体积云向地形和水面投射阴影。",
                "Projects moving volumetric cloud shadows onto terrain, water, and atmosphere.",
                "cloud shadow sky 云影 阴影",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.CLOUD_SHADOWS), Setting.CLOUD_SHADOWS.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.CLOUD_SHADOWS),
                v -> h.saveGraphics(Map.of(Setting.CLOUD_SHADOWS, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.CLOUD_SHADOWS),
                () -> h.saveGraphics(Map.of(Setting.CLOUD_SHADOWS, FOLLOW)),
                () -> isCloudsDisabled(h) ? txt(h, "体积云已关闭", "Volumetric clouds disabled") : null,
                () -> reportRawOnOff(h, "CloudShadows")));

        list.add(slider("cloud_coverage", Category.SKY, g1Zh, g1En,
                "晴天云量", "Fair-Weather Cloud Coverage",
                "控制晴天时的低空云覆盖比例（0% 万里无云 ～ 100% 浓云密布，默认 50%）。雨雪天气会自动接管云量。",
                "Controls fair-weather low cloud coverage (0% clear sky to 100% overcast, default 50%).",
                "cloud coverage clear overcast 云量 晴天 多云",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.CLOUD_COVERAGE), Setting.CLOUD_COVERAGE.effectiveKey,
                0, 100, 5,
                () -> h.graphics().getOrDefault(Setting.CLOUD_COVERAGE, 50),
                v -> h.saveGraphics(Map.of(Setting.CLOUD_COVERAGE, v)),
                v -> v + "%",
                () -> h.graphics().isOverridden(Setting.CLOUD_COVERAGE),
                () -> h.saveGraphics(Map.of(Setting.CLOUD_COVERAGE, FOLLOW)),
                () -> isCloudsDisabled(h) ? txt(h, "体积云已关闭", "Volumetric clouds disabled") : null,
                () -> reportPercentFloat(h, "mcue.Clouds.Coverage")));

        String g2Zh = "大气与雾效", g2En = "Atmosphere & Fog";
        list.add(cycle("volumetric_fog", Category.SKY, g2Zh, g2En,
                "体积雾与丁达尔光", "Volumetric Fog & God Rays",
                "调整主世界体积雾的精细度。纯光栅下，出现局部低云或附近有启用水面交互（P3）的瀑布时才使用雾格。关闭后也会停用局部低云。",
                "Sets Overworld fog detail. Raster uses the grid for local low clouds or nearby waterfalls with P3 enabled. Off also disables local low clouds.",
                "volumetric fog god rays tyndall cinematic 体积雾 丁达尔 光柱 耶稣光 电影级",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.FOG_GRID), Setting.FOG_GRID.effectiveKey,
                List.of(FOLLOW, 0, 24, 16, 12, 8, 4),
                () -> {
                    int g = h.graphics().get(Setting.FOG_GRID);
                    if (g == FOLLOW || g == 0 || g == 24 || g == 16 || g == 12 || g == 8 || g == 4) return g;
                    return g > 20 ? 24 : (g > 14 ? 16 : (g > 10 ? 12 : (g > 6 ? 8 : 4)));
                },
                v -> h.saveGraphics(Map.of(Setting.FOG_GRID, v)),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 0 -> off(h);
                    case 24 -> txt(h, "低（省性能）", "Low");
                    case 16 -> txt(h, "中 (16 px)", "Medium (16 px)");
                    case 12 -> txt(h, "高 (12 px)", "High (12 px)");
                    case 8 -> txt(h, "极高 (8 px)", "Ultra (8 px)");
                    default -> txt(h, "电影级 (4 px)", "Cinematic (4 px)");
                },
                () -> h.graphics().isOverridden(Setting.FOG_GRID),
                () -> h.saveGraphics(Map.of(Setting.FOG_GRID, FOLLOW)),
                () -> null,
                () -> reportFogGrid(h.effective(), h.chinese())));

        list.add(slider("fog_density", Category.SKY, g2Zh, g2En,
                "大气雾浓度", "Atmospheric Fog Density",
                "调节远景空气雾与体积雾的浓淡程度（0% 极度通透看清远方建筑 ～ 200% 浓郁雾气，默认 100%）。",
                "Scales distant aerial haze and fog density (0% crystal clear view to 200% thick mist, default 100%).",
                "fog haze mist distance visibility 雾 浓度 通透 远景 能见度",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.FOG_DENSITY), Setting.FOG_DENSITY.effectiveKey,
                0, 200, 5,
                () -> h.graphics().getOrDefault(Setting.FOG_DENSITY, 100),
                v -> h.saveGraphics(Map.of(Setting.FOG_DENSITY, v)),
                v -> v == 0 ? txt(h, "关闭 (0%)", "Off (0%)") : v + "%",
                () -> h.graphics().isOverridden(Setting.FOG_DENSITY),
                () -> h.saveGraphics(Map.of(Setting.FOG_DENSITY, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "FogDensity")));

        String g3Zh = "天气与地面响应", g3En = "Weather & Surface Response";
        list.add(externalSkyToggle(h, Setting.WEATHER_BACKEND, g3Zh, g3En,
                "UDW 天气效果", "UDW Weather Effects",
                "开启后请求使用 Ultra Dynamic Weather 的天气效果。缺少本地资产或可用适配类时使用内置天气效果。",
                "Requests Ultra Dynamic Weather effects. Falls back to built-in weather if local assets or a working adapter are unavailable.",
                "udw ultra dynamic weather weather backend rain snow lightning 天气 雨雪 雷电", Impact.MEDIUM));
        list.add(weatherDetail(h, Setting.WEATHER_LENS_FX, "镜头雨滴与边霜", "Lens rain and frost",
                "需要本地 UDW。控制露天降水时镜头上的水珠和霜花，拍照时隐藏。",
                "Requires local UDW. Controls rain and frost on the lens outdoors. Hidden in photo mode."));
        list.add(weatherDetail(h, Setting.FOLIAGE_WIND, "植被随风摆动", "Foliage wind",
                "树叶和花草跟随天气摆动，极高及以上画质同步更新树影。",
                "Animate leaves and plants in the wind. Shadows move on Ultra and Cinematic."));
        list.add(weatherDetail(h, Setting.DYNAMIC_SNOW, "动态积雪", "Dynamic snow",
                "露天表面会在降雪时逐渐变白，融雪后留下湿痕。",
                "Accumulate snow on exposed surfaces and leave wet patches as it melts."));
        list.add(weatherDetail(h, Setting.CLOUD_LIGHT_RAYS, "云隙光柱", "Cloud light rays",
                "需要本地 UDS。阳光穿过云隙时增加可见光柱。",
                "Requires local UDS. Adds shafts of sunlight through broken clouds."));
        list.add(cycle("rain_wetness", Category.SKY, g3Zh, g3En,
                "雨后地面打湿与积水", "Rain Wetness & Puddles",
                "控制下雨时露天地面变暗变湿与形成镜面水洼反光的效果。如果觉得雨地太光滑反光，可切为「仅表面微湿」或关闭。",
                "Controls rain surface darkening and glossy puddle reflections on exposed ground.",
                "rain wet puddle reflection gloss 雨 积水 水洼 打湿 反光",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.RAIN_WETNESS), Setting.RAIN_WETNESS.effectiveKey,
                List.of(FOLLOW, 2, 1, 0),
                () -> h.graphics().get(Setting.RAIN_WETNESS),
                v -> h.saveGraphics(Map.of(Setting.RAIN_WETNESS, v)),
                v -> switch (v) {
                    case FOLLOW -> txt(h, "默认（完整积水反光）", "Default (Full Puddles)");
                    case 2 -> txt(h, "完整积水反光", "Full Puddles");
                    case 1 -> txt(h, "仅表面微湿（无水洼）", "Wet Surface Only");
                    default -> off(h);
                },
                () -> h.graphics().isOverridden(Setting.RAIN_WETNESS),
                () -> h.saveGraphics(Map.of(Setting.RAIN_WETNESS, FOLLOW)),
                () -> null,
                () -> {
                    String raw = h.effective().get("RainWetness");
                    if (raw == null) return null;
                    return switch (raw) {
                        case "0" -> off(h);
                        case "1" -> txt(h, "仅微湿", "Wet Only");
                        default -> txt(h, "完整积水", "Full Puddles");
                    };
                }));

        list.add(cycle("puddle_depressions", Category.SKY, g3Zh, g3En,
                "水洼凹陷", "Puddle Depressions",
                "让积水下的砖面显出浅凹。水面反光和脚步波纹仍沿用原有表面，碰撞与行走高度由 Minecraft 决定。默认关闭。",
                "Adds a shallow depth effect beneath puddles. The reflective surface and footstep ripples stay at the original level, and Minecraft still determines collision and walking height. Off by default.",
                "rain puddle depression parallax water basin 雨 积水 水洼 凹陷 水底 视差",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.PUDDLE_DEPRESSIONS), Setting.PUDDLE_DEPRESSIONS.effectiveKey,
                List.of(0, 1),
                () -> h.graphics().getOrDefault(Setting.PUDDLE_DEPRESSIONS, 0),
                v -> h.saveGraphics(Map.of(Setting.PUDDLE_DEPRESSIONS, v)),
                v -> onOff(h, v),
                () -> h.graphics().isOverridden(Setting.PUDDLE_DEPRESSIONS),
                () -> h.saveGraphics(Map.of(Setting.PUDDLE_DEPRESSIONS, FOLLOW)),
                () -> null,
                () -> reportRawOnOff(h, Setting.PUDDLE_DEPRESSIONS.effectiveKey)));

        list.add(slider("precip_density", Category.SKY, g3Zh, g3En,
                "雨雪粒子密度", "Rain & Snow Density",
                "控制下雨和下雪时周围 3D 雨丝与飘雪的密集程度（0% 关闭雨雪颗粒，100% 默认，150% 暴雨暴雪）。",
                "Scales 3D rain streak and drifting snowflake count (0% disables precipitation particles).",
                "rain snow storm precipitation particles 雨 雪 下雨 下雪 粒子",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.PRECIP_DENSITY), Setting.PRECIP_DENSITY.effectiveKey,
                0, 150, 10,
                () -> h.graphics().getOrDefault(Setting.PRECIP_DENSITY, 100),
                v -> h.saveGraphics(Map.of(Setting.PRECIP_DENSITY, v)),
                v -> v == 0 ? off(h) : v + "%",
                () -> h.graphics().isOverridden(Setting.PRECIP_DENSITY),
                () -> h.saveGraphics(Map.of(Setting.PRECIP_DENSITY, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "PrecipDensity")));

        list.add(endToggle(h, Setting.END_SKY_FLASH, BridgeGraphicsSettings.DEFAULT_END_SKY_FLASH, Impact.LOW,
                "末地闪光", "End Flash",
                "将 Minecraft 末地闪光渲染为短暂的黑洞爆发。默认开启，可随时关闭。",
                "Renders Minecraft End flashes as brief black-hole bursts. On by default and can be turned off anytime.",
                "end sky flash supernova brightness 末地 闪光 超新星 光敏"));
        list.add(endToggle(h, Setting.END_SHELL, 0, Impact.HIGH,
                "球壳远景", "Spherical Terrain LOD",
                "在末地显示弯曲的远景岛屿。默认关闭。",
                "Draws distant End islands on a curved shell. Off by default.",
                "end shell lod terrain 末地 球壳 远景 岛屿"));
        list.add(endToggle(h, Setting.END_AUTO_SHELL_RADIUS, 1, Impact.LOW,
                "自适应球壳半径", "Adaptive Shell Radius",
                "按有效视距平滑调整球壳半径和黑洞距离。关闭后使用固定半径。",
                "Smoothly adjusts the shell radius and black hole distance with render distance. Off uses a fixed radius.",
                "end shell radius view distance 末地 曲率 半径 视距 黑洞"));
        list.add(endToggle(h, Setting.END_RIM_DARKENING, 1, Impact.NONE,
                "外圈渐暗", "Rim Darkening",
                "让最远的岛屿随淡出逐渐变暗。关闭后仍有外圈虚化。",
                "Darkens the outer islands as they fade. Turning it off keeps the dithered fade.",
                "end shell fade darkening 末地 边缘 外圈 虚化 淡出"));
        list.add(endToggle(h, Setting.END_LENS, 0, Impact.LOW,
                "远景地形透镜", "Distant Terrain Lensing",
                "让黑洞附近的末地远景地形发生屏幕空间偏折。天空和黑洞使用自身的透镜效果。",
                "Adds screen-space distortion to distant End terrain near the black hole. The sky and black hole use their own lensing.",
                "end lens black hole distortion 末地 引力 透镜 黑洞 扭曲"));
    }

    private static OptionEntry weatherDetail(Host h, Setting setting, String zh, String en, String descZh, String descEn) {
        boolean lens = setting == Setting.WEATHER_LENS_FX;
        return cycle(setting.key, Category.SKY, "天气与地面响应", "Weather & Surface Response",
                zh, en, descZh, descEn, zh + " " + en + " weather 天气",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(setting), setting.effectiveKey, lens ? List.of(FOLLOW, 0, 1, 2) : List.of(FOLLOW, 0, 1),
                () -> h.graphics().get(setting), v -> h.saveGraphics(Map.of(setting, v)),
                v -> v == FOLLOW ? txt(h, "跟随画质", "Follow preset")
                        : lens && v > 0 ? (v == 1 ? txt(h, "轻微", "Subtle") : txt(h, "电影", "Cinematic")) : onOff(h, v),
                () -> h.graphics().isOverridden(setting), () -> h.saveGraphics(Map.of(setting, FOLLOW)),
                () -> null, () -> lens ? h.effective().get(setting.effectiveKey) : reportRawOnOff(h, setting.effectiveKey));
    }

    private static OptionEntry externalSkyToggle(Host h, Setting setting, String groupZh, String groupEn,
                                                 String nameZh, String nameEn, String descZh, String descEn,
                                                 String keywords, Impact impact) {
        return cycle(setting.key, Category.SKY, groupZh, groupEn, nameZh, nameEn, descZh, descEn, keywords,
                impact, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(setting), setting.effectiveKey, List.of(0, 1),
                () -> h.graphics().get(setting),
                v -> h.saveGraphics(Map.of(setting, v)),
                v -> v == FOLLOW ? txt(h, "默认关闭", "Off by default") : onOff(h, v),
                () -> h.graphics().isOverridden(setting),
                () -> h.saveGraphics(Map.of(setting, FOLLOW)),
                () -> null, () -> null);
    }

    private static OptionEntry endToggle(Host h, Setting setting, int defaultValue, Impact impact,
                                         String nameZh, String nameEn, String descZh, String descEn, String keywords) {
        return cycle(setting.key, Category.SKY, "末地", "The End", nameZh, nameEn, descZh, descEn, keywords,
                impact, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(setting), setting.effectiveKey, List.of(0, 1),
                () -> h.graphics().getOrDefault(setting, defaultValue),
                v -> h.saveGraphics(Map.of(setting, v)),
                v -> onOff(h, v),
                () -> h.graphics().isOverridden(setting),
                () -> h.saveGraphics(Map.of(setting, FOLLOW)),
                () -> null, () -> reportRawOnOff(h, setting.effectiveKey));
    }

    // -------------------------------------------------------------------------
    // 4. WATER (P1 / P2 / P3)
    // -------------------------------------------------------------------------
    private static void addWater(List<OptionEntry> list, Host h) {
        String g1Zh = "水体物理模拟（性能）", g1En = "Water Simulation & Optics";
        list.add(cycle("water_preset", Category.WATER, g1Zh, g1En,
                "水体综合质量", "Water Quality Preset",
                "一键组合水体 P1 逐面材质、P2 水下物理光学/焦散/光柱，以及 P3 动态涟漪/FFT 几何波浪/瀑布水雾。",
                "Quickly configures face-aware water (P1), underwater optics/caustics (P2), and waves/ripples (P3).",
                "water preset p1 p2 p3 waves caustics 水体 水 预设 波浪 焦散",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.WATER_P1, Setting.WATER_P2, Setting.WATER_P3, Setting.WATER_WAVES,
                        Setting.WATER_VOLUME, Setting.WATER_CAUSTICS, Setting.WATER_PARTICLES), null,
                List.of(FOLLOW, 0, 1, 2),
                () -> inferWaterPreset(h),
                v -> applyWaterPreset(h, v),
                v -> switch (v) {
                    case FOLLOW -> follow(h);
                    case 0 -> txt(h, "基础（最省性能）", "Basic (Fast)");
                    case 1 -> txt(h, "精细（水下光学 + 焦散）", "Detailed (Optics + Caustics)");
                    default -> txt(h, "逼真（完整波浪与交互）", "Realistic (Full Waves + P3)");
                },
                () -> h.graphics().isOverridden(Setting.WATER_P1)
                        || h.graphics().isOverridden(Setting.WATER_P2)
                        || h.graphics().isOverridden(Setting.WATER_P3)
                        || h.graphics().isOverridden(Setting.WATER_WAVES),
                () -> applyWaterPreset(h, FOLLOW),
                () -> null, () -> null));

        list.add(cycle("water_p1", Category.WATER, g1Zh, g1En,
                "逐面高级水体 (P1)", "Face-Aware Water (P1)",
                "区分水面、玻璃贴面、跌水瀑布、岸湿与入水白沫；关闭后退回基础水体着色。",
                "Enables shore distance, flow alignment, waterfalls, aeration foam, and wet shores.",
                "water p1 foam waterfall shore 逐面 水体 白沫 瀑布",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.WATER_P1), Setting.WATER_P1.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_P1),
                v -> h.saveGraphics(Map.of(Setting.WATER_P1, v)),
                v -> v == FOLLOW ? txt(h, "默认（开）", "Default (On)") : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_P1),
                () -> h.saveGraphics(Map.of(Setting.WATER_P1, FOLLOW)),
                () -> null,
                () -> reportRawOnOff(h, "mc.Water.P1")));

        list.add(cycle("water_p2", Category.WATER, g1Zh, g1En,
                "水下物理光学与半浸水线 (P2)", "Underwater Optics & Waterline (P2)",
                Platform.isMac() ? "逐像素计算水中光程、RGB 吸收与散射，显示半浸入水面时的水线。手动选择的五档画质均默认开启。"
                        : "逐像素计算真实水中光程、RGB 吸收/散射与半浸入水面时的真实水线分割（性能档默认关闭，均衡及以上开启）。",
                Platform.isMac() ? "Computes optical depth, RGB absorption and scattering, and the waterline when partially submerged. Enabled on all five manually selected presets."
                        : "Per-pixel underwater optical depth, RGB extinction/scattering, and half-submerged waterline (off on Performance, on for Balanced+).",
                "water p2 underwater optics waterline 水下 光学 水线",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.WATER_P2), Setting.WATER_P2.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_P2),
                v -> h.saveGraphics(Map.of(Setting.WATER_P2, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_P2),
                () -> h.saveGraphics(Map.of(Setting.WATER_P2, FOLLOW)),
                () -> null,
                () -> reportRawOnOff(h, "mc.Water.P2")));

        if (Platform.isWindows()) {
            list.add(cycle("natural_water", Category.WATER, g1Zh, g1En,
                    "自然水体", "Natural Water",
                    "重启渲染器后启用连续流场、曲面、随流泡沫、瀑布、水花和岸边环境响应。跟随画质时，高、纯光栅高、极高和电影级默认开启。水花还需开启 P3 和「瀑布雾气与水花」。",
                    "Enables flow, curved surfaces, foam transport, waterfalls, splashes and shoreline effects on renderer restart. Defaults on for High, Raster High, Ultra and Cinematic. Splashes also require P3 and Waterfall Mist & Splashes.",
                    "natural water flow waterfall foam splash 自然水体 流场 曲面 瀑布 泡沫 水花",
                    Impact.HIGH, ApplyTiming.RESTART_UE, Persistence.KEPT_ON_PRESET, false,
                    Set.of(Setting.NATURAL_WATER), Setting.NATURAL_WATER.effectiveKey,
                    List.of(FOLLOW, 1, 0),
                    () -> h.graphics().get(Setting.NATURAL_WATER),
                    v -> h.saveGraphics(Map.of(Setting.NATURAL_WATER, v)),
                    v -> v == FOLLOW ? follow(h) : onOff(h, v),
                    () -> h.graphics().isOverridden(Setting.NATURAL_WATER),
                    () -> h.saveGraphics(Map.of(Setting.NATURAL_WATER, FOLLOW)),
                    () -> null,
                    () -> {
                        String actual = reportRawOnOff(h, Setting.NATURAL_WATER.effectiveKey);
                        if (actual == null) return null;
                        return naturalWaterRestart(h.effective(), WorldBridge.INSTANCE.connectedWithoutFluidHabitat())
                                ? actual + txt(h, "（待重启）", " (restart pending)") : actual;
                    }));
        }

        list.add(cycle("water_p3", Category.WATER, g1Zh, g1En,
                "水面交互涟漪 (P3)", "Interactive Water Ripples (P3)",
                "模拟玩家、生物、船尾迹、雨滴和瀑布在浅水激起的实时涟漪（高及以上默认开启；电影级升级至 1024² 高精度模拟）。",
                "Simulates real-time shallow-water ripples from players, mobs, boat wakes, rain, and waterfalls (on for High+, 1024² on Cinematic).",
                "water p3 ripple boat waterfall 涟漪 船 尾迹 瀑布",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.WATER_P3), Setting.WATER_P3.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_P3),
                v -> h.saveGraphics(Map.of(Setting.WATER_P3, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_P3),
                () -> h.saveGraphics(Map.of(Setting.WATER_P3, FOLLOW)),
                () -> null,
                () -> reportRawOnOff(h, "WaterP3")));

        list.add(cycle("water_waves", Category.WATER, g1Zh, g1En,
                "水面几何波浪起伏", "3D Water Wave Displacement",
                "在开阔深水顶面启用 FFT 垂直波浪起伏（近岸自动锁定平齐防穿模）。",
                "Enables physical FFT vertical wave displacement on open deep water while locking shore edges.",
                "water waves wpo fft displacement 波浪 起伏 水面",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.WATER_WAVES), Setting.WATER_WAVES.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_WAVES),
                v -> h.saveGraphics(Map.of(Setting.WATER_WAVES, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_WAVES),
                () -> h.saveGraphics(Map.of(Setting.WATER_WAVES, FOLLOW)),
                () -> isWaterP3Disabled(h) ? txt(h, "需先开启「水面交互 (P3)」", "Requires Water Interaction (P3)") : null,
                () -> reportRawOnOff(h, "WaterWaves")));

        list.add(cycle("water_volume", Category.WATER, g1Zh, g1En,
                "水下太阳光柱", "Underwater Sun Shafts",
                "在阳光照射的水体中计算半分辨率体积散射，呈现清澈的水下丁达尔光束。",
                "Renders volumetric underwater god rays from sunlight and nearby submerged lights.",
                "water volume sun shaft god ray 水下 光柱 体积光",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.WATER_VOLUME), Setting.WATER_VOLUME.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_VOLUME),
                v -> h.saveGraphics(Map.of(Setting.WATER_VOLUME, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_VOLUME),
                () -> h.saveGraphics(Map.of(Setting.WATER_VOLUME, FOLLOW)),
                () -> h.graphics().get(Setting.WATER_P2) == 0 ? txt(h, "需先开启「水下物理光学 (P2)」", "Requires Water Optics (P2)") : null,
                () -> reportRawOnOff(h, "mc.Water.P2.Volume")));

        list.add(cycle("water_caustics", Category.WATER, g1Zh, g1En,
                "水底阳光焦散", "Underwater Caustics",
                "在受阳光照射的水底方块表面投射动态折射波纹光网。",
                "Projects animated solar caustic patterns onto sunlit underwater terrain.",
                "caustics water sunlight 水底 焦散 波光",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.WATER_CAUSTICS), Setting.WATER_CAUSTICS.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_CAUSTICS),
                v -> h.saveGraphics(Map.of(Setting.WATER_CAUSTICS, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_CAUSTICS),
                () -> h.saveGraphics(Map.of(Setting.WATER_CAUSTICS, FOLLOW)),
                () -> h.graphics().get(Setting.WATER_P2) == 0 ? txt(h, "需先开启「水下物理光学 (P2)」", "Requires Water Optics (P2)") : null,
                () -> reportRawOnOff(h, "mc.Water.P2.Caustics")));

        list.add(cycle("water_particles", Category.WATER, g1Zh, g1En,
                "水下浮游微粒与气泡柱", "Plankton & Bubble Columns",
                "显示水下浮游微粒和气泡柱。关闭后如需保留水面飞溅，请单独开启「瀑布雾气与水花」。",
                "Shows underwater plankton and bubble columns. To keep surface spray when this is off, explicitly enable Waterfall Mist & Splashes.",
                "plankton bubbles underwater particles 浮游 气泡 水下粒子",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, false,
                Set.of(Setting.WATER_PARTICLES), Setting.WATER_PARTICLES.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_PARTICLES),
                v -> h.saveGraphics(Map.of(Setting.WATER_PARTICLES, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_PARTICLES),
                () -> h.saveGraphics(Map.of(Setting.WATER_PARTICLES, FOLLOW)),
                () -> null,
                () -> reportRawOnOff(h, "mc.Water.P2.Plankton")));

        String g2Zh = "水体外观偏好（切档保留）", g2En = "Water Appearance (Kept Across Presets)";
        list.add(cycle("water_smoothing", Category.WATER, g2Zh, g2En,
                "水面平滑", "Water Surface Smoothing",
                "默认关闭，保留细密的波纹和较强的折射。开启后减弱细波和折射，减少反光闪烁。反射时域降噪可在光照设置中单独调整。",
                "Off by default for detailed ripples and stronger refraction. Turn on to soften fine waves and refraction and reduce shimmer. Lighting settings can override reflection denoising.",
                "water surface smoothing waves refraction denoising 水面 平滑 光滑 模糊 波纹 折射 降噪",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.WATER_SMOOTHING), Setting.WATER_SMOOTHING.effectiveKey, List.of(0, 1),
                () -> h.graphics().getOrDefault(Setting.WATER_SMOOTHING, 0),
                v -> h.saveGraphics(Map.of(Setting.WATER_SMOOTHING, v)),
                v -> onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_SMOOTHING),
                () -> h.saveGraphics(Map.of(Setting.WATER_SMOOTHING, FOLLOW)),
                () -> null,
                () -> reportRawOnOff(h, Setting.WATER_SMOOTHING.effectiveKey)));

        list.add(cycle("water_surface_particles", Category.WATER, g2Zh, g2En,
                "瀑布雾气与水花", "Waterfall Mist & Splashes",
                "显示瀑布落点的雾气、入水飞溅和雨滴水花。跟随设置时，高及以上沿用水下粒子的开关，低档默认关闭。",
                "Shows waterfall mist, entry splashes and rain crowns. Follows underwater particles on High and above. Defaults off on lower tiers.",
                "water mist fog spray splash rain crown 瀑布 水雾 雾气球 水花 飞溅",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.WATER_SURFACE_PARTICLES), Setting.WATER_SURFACE_PARTICLES.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_SURFACE_PARTICLES),
                v -> h.saveGraphics(Map.of(Setting.WATER_SURFACE_PARTICLES, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_SURFACE_PARTICLES),
                () -> h.saveGraphics(Map.of(Setting.WATER_SURFACE_PARTICLES, FOLLOW)),
                () -> isWaterP3Disabled(h) ? txt(h, "需先开启「水面交互涟漪 (P3)」", "Requires Interactive Water Ripples (P3)") : null,
                () -> reportRawOnOff(h, Setting.WATER_SURFACE_PARTICLES.effectiveKey)));

        list.add(cycle("water_foam", Category.WATER, g2Zh, g2En,
                "水面泡沫", "Water Surface Foam",
                "显示岸边、浪尖、船尾迹和瀑布的白沫。",
                "Shows foam at shores, wave crests, boat wakes, and waterfalls.",
                "water foam whitecaps 泡沫 白沫 浪花",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.WATER_FOAM), Setting.WATER_FOAM.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_FOAM),
                v -> h.saveGraphics(Map.of(Setting.WATER_FOAM, v)),
                v -> v == FOLLOW ? txt(h, "自动", "Auto") : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_FOAM),
                () -> h.saveGraphics(Map.of(Setting.WATER_FOAM, FOLLOW)),
                () -> null,
                () -> reportRawOnOff(h, Setting.WATER_FOAM.effectiveKey)));

        list.add(slider("water_clarity", Category.WATER, g2Zh, g2En,
                "水体清澈度（透光）", "Water Clarity (Transparency)",
                "向右拉让更多光线穿透水体，水底更清澈通透（100% 为默认物理吸收，200%+ 为热带清泉效果）。",
                "Higher values let more light penetrate the water for a clearer view of the seabed (100% is physical default).",
                "water clarity absorption transparent clear 清澈 透明 水底 吸收",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.WATER_ABSORPTION), Setting.WATER_ABSORPTION.effectiveKey,
                50, 400, 10,
                () -> BridgeGraphicsSettings.clarityFromAbsorption(h.graphics().getOrDefault(Setting.WATER_ABSORPTION, 100)),
                v -> h.saveGraphics(Map.of(Setting.WATER_ABSORPTION, BridgeGraphicsSettings.absorptionFromClarity(v))),
                v -> v == 100 ? txt(h, "100%（默认）", "100% (Default)") : v + "%",
                () -> h.graphics().isOverridden(Setting.WATER_ABSORPTION),
                () -> h.saveGraphics(Map.of(Setting.WATER_ABSORPTION, FOLLOW)),
                () -> null,
                () -> {
                    String raw = h.effective().get("WaterAbsorption");
                    if (raw == null) return null;
                    try {
                        int abs = Integer.parseInt(raw);
                        return BridgeGraphicsSettings.clarityFromAbsorption(abs) + "% ("
                                + txt(h, "吸收 ", "Abs ") + abs + "%)";
                    } catch (NumberFormatException ignored) {
                        return null;
                    }
                }));

        list.add(slider("water_haze", Category.WATER, g2Zh, g2En,
                "水下光雾强度", "Underwater Haze & Scattering",
                "控制水体散射产生的朦胧水雾与光柱浓郁度。0% 如玻璃水般无雾，100% 为默认写实效果。",
                "Controls underwater scattering haze and light-shaft intensity. 0% is crystal clear; 100% is default.",
                "water scattering haze fog underwater 水雾 浑浊 散射",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.WATER_SCATTERING), Setting.WATER_SCATTERING.effectiveKey,
                0, 200, 5,
                () -> h.graphics().getOrDefault(Setting.WATER_SCATTERING, 100),
                v -> h.saveGraphics(Map.of(Setting.WATER_SCATTERING, v)),
                v -> v == 100 ? txt(h, "100%（默认）", "100% (Default)") : v + "%",
                () -> h.graphics().isOverridden(Setting.WATER_SCATTERING),
                () -> h.saveGraphics(Map.of(Setting.WATER_SCATTERING, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "WaterScattering")));

        list.add(cycle("water_lens_fx", Category.WATER, g2Zh, g2En,
                "出水镜头水膜与水线折射", "Lens Water Film & Distortion",
                "潜出水面时的短暂镜头水膜效果，以及半浸入水面时的水线微弱折射扭曲。",
                "Brief water film on the lens after surfacing and subtle waterline refraction distortion.",
                "water film distortion lens 镜头 水膜 折射 水线",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.WATER_LENS_FX), Setting.WATER_LENS_FX.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.WATER_LENS_FX),
                v -> h.saveGraphics(Map.of(Setting.WATER_LENS_FX, v)),
                v -> v == FOLLOW ? txt(h, "默认（开）", "Default (On)") : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.WATER_LENS_FX),
                () -> h.saveGraphics(Map.of(Setting.WATER_LENS_FX, FOLLOW)),
                () -> h.graphics().get(Setting.WATER_P2) == 0 ? txt(h, "需先开启「水下物理光学 (P2)」", "Requires Water Optics (P2)") : null,
                () -> reportRawOnOff(h, "mc.Water.P2.Film")));

        list.add(slider("water_labpbr_normals", Category.WATER, g2Zh, g2En,
                "资源包水法线混合", "LabPBR Water Normal Blend",
                "使用带高清法线的 LabPBR 资源包时，将资源包水法线混入 UE 物理水波的比例（默认 0% 纯物理波纹）。",
                "Blends high-resolution LabPBR resource-pack water normals into the physical FFT water waves.",
                "labpbr water normal pack 资源包 法线 水波",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.WATER_LABPBR_NORMALS), Setting.WATER_LABPBR_NORMALS.effectiveKey,
                0, 100, 5,
                () -> h.graphics().getOrDefault(Setting.WATER_LABPBR_NORMALS, 0),
                v -> h.saveGraphics(Map.of(Setting.WATER_LABPBR_NORMALS, v)),
                v -> v + "%",
                () -> h.graphics().isOverridden(Setting.WATER_LABPBR_NORMALS),
                () -> h.saveGraphics(Map.of(Setting.WATER_LABPBR_NORMALS, FOLLOW)),
                () -> null,
                () -> reportPercentFloat(h, "mcue.Water.LabPbrNormalWeight")));
    }

    // -------------------------------------------------------------------------
    // 5. COLOR & POST-PROCESSING
    // -------------------------------------------------------------------------
    private static void addColor(List<OptionEntry> list, Host h) {
        String g1Zh = "曝光与明暗可读性", g1En = "Exposure & Legibility";
        list.add(cycle("exposure_mode", Category.COLOR, g1Zh, g1En,
                "曝光模式", "Exposure Mode",
                "智能自动按昼夜、天气与室内屋顶遮挡锚定测光，避免抬头变黑或进洞闪瞎；柔和进一步收紧亮度波动；固定则完全关闭相机测光波动。",
                "Auto adapts smoothly to day/night and interiors. Gentle reduces swing further. Fixed disables camera metering pumping.",
                "exposure auto brightness eye adaptation 曝光 自动曝光 测光 忽明忽暗",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.EXPOSURE_MODE), Setting.EXPOSURE_MODE.effectiveKey,
                List.of(FOLLOW, 1, 2, 0),
                () -> h.graphics().get(Setting.EXPOSURE_MODE),
                v -> h.saveGraphics(Map.of(Setting.EXPOSURE_MODE, v)),
                v -> switch (v) {
                    case FOLLOW -> txt(h, "默认（智能自动）", "Default (Auto)");
                    case 2 -> txt(h, "柔和自动", "Gentle Auto");
                    case 0 -> txt(h, "固定曝光", "Fixed Exposure");
                    default -> txt(h, "智能自动", "Smart Auto");
                },
                () -> h.graphics().isOverridden(Setting.EXPOSURE_MODE),
                () -> h.saveGraphics(Map.of(Setting.EXPOSURE_MODE, FOLLOW)),
                () -> null,
                () -> {
                    String raw = h.effective().get("ExposureMode");
                    if (raw == null) return null;
                    return switch (raw) {
                        case "0" -> txt(h, "固定", "Fixed");
                        case "2" -> txt(h, "柔和", "Gentle");
                        default -> txt(h, "自动", "Auto");
                    };
                }));

        list.add(slider("exposure_bias", Category.COLOR, g1Zh, g1En,
                "画面亮度（曝光补偿）", "Brightness (Exposure Bias)",
                "整体画面曝光微调（-2.0 至 +2.0 EV）。所有曝光模式下均生效，拖动可实时预览画面明暗。",
                "Overall brightness offset (-2.0 to +2.0 EV). Applies in all exposure modes.",
                "brightness exposure gamma ev 亮度 曝光 变亮 变暗",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.EXPOSURE_BIAS), Setting.EXPOSURE_BIAS.effectiveKey,
                0, 40, 1,
                () -> h.graphics().getOrDefault(Setting.EXPOSURE_BIAS, 20),
                v -> h.saveGraphics(Map.of(Setting.EXPOSURE_BIAS, v)),
                VoxGlintOptionCatalog::formatEv,
                () -> h.graphics().isOverridden(Setting.EXPOSURE_BIAS),
                () -> h.saveGraphics(Map.of(Setting.EXPOSURE_BIAS, FOLLOW)),
                () -> null,
                () -> {
                    String raw = h.effective().get("ExposureBias");
                    if (raw == null) return null;
                    try { return formatEv(Integer.parseInt(raw)); } catch (NumberFormatException ignored) { return null; }
                }));

        list.add(slider("local_exposure", Category.COLOR, g1Zh, g1En,
                "明暗平衡（局部曝光）", "Shadow & Highlight Balance",
                "柔和压制刺眼高光并提亮死黑阴影，防止看窗外或进出洞口时高光一片白、暗部一片黑（默认 60%）。",
                "Compresses harsh highlights and lifts crushed shadows simultaneously (default 60%).",
                "local exposure hdr shadow highlight 局部曝光 过曝 死黑 平衡",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.LOCAL_EXPOSURE), Setting.LOCAL_EXPOSURE.effectiveKey,
                0, 100, 5,
                () -> h.graphics().getOrDefault(Setting.LOCAL_EXPOSURE, 60),
                v -> h.saveGraphics(Map.of(Setting.LOCAL_EXPOSURE, v)),
                v -> v == 0 ? off(h) : v + "%",
                () -> h.graphics().isOverridden(Setting.LOCAL_EXPOSURE),
                () -> h.saveGraphics(Map.of(Setting.LOCAL_EXPOSURE, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "LocalExposure")));

        list.add(slider("cave_brightness", Category.COLOR, g1Zh, g1En,
                "夜晚与洞穴保底亮度", "Night & Cave Minimum Light",
                "为无光洞穴和深夜提供可选的保底亮度。默认 0%，完全无光处保持纯黑。",
                "Optional fill light for unlit caves and nights. Defaults to 0% for pitch-black darkness.",
                "cave night dark ambient floor mining 洞穴 夜晚 矿洞 太黑 保底亮度",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.CAVE_BRIGHTNESS), Setting.CAVE_BRIGHTNESS.effectiveKey,
                0, 200, 10,
                () -> h.graphics().getOrDefault(Setting.CAVE_BRIGHTNESS, 0),
                v -> h.saveGraphics(Map.of(Setting.CAVE_BRIGHTNESS, v)),
                v -> v == 0 ? txt(h, "0%（纯黑写实）", "0% (Pitch Dark)") : v + "%",
                () -> h.graphics().isOverridden(Setting.CAVE_BRIGHTNESS),
                () -> h.saveGraphics(Map.of(Setting.CAVE_BRIGHTNESS, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "CaveBrightness")));

        String g2Zh = "色彩与调色风格", g2En = "Color Grading";
        list.add(cycle("color_style", Category.COLOR, g2Zh, g2En,
                "色彩风格预设", "Color Style Preset",
                "快速切换整体画面色感，也可通过下方饱和度、对比度和色温自由微调。",
                "Quickly switch overall color mood, or fine-tune saturation, contrast, and temperature below.",
                "color grading style cinematic vibrant warm cool 色彩 调色 风格 滤镜 鲜艳 暖调",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.SATURATION, Setting.CONTRAST, Setting.COLOR_TEMP), null,
                List.of(0, 1, 2, 3),
                () -> inferColorStyle(h),
                v -> applyColorStyle(h, v),
                v -> {
                    int detected = inferColorStyle(h);
                    if (detected == -1) return txt(h, "自定义", "Custom");
                    return switch (v) {
                        case 1 -> txt(h, "暖阳电影", "Warm Cinematic");
                        case 2 -> txt(h, "清透鲜艳", "Vibrant & Crisp");
                        case 3 -> txt(h, "冷冽高对比", "Cool High-Contrast");
                        default -> txt(h, "写实自然（默认）", "Natural (Default)");
                    };
                },
                () -> h.graphics().isOverridden(Setting.SATURATION)
                        || h.graphics().isOverridden(Setting.CONTRAST)
                        || h.graphics().isOverridden(Setting.COLOR_TEMP),
                () -> applyColorStyle(h, 0),
                () -> null, () -> null));

        list.add(slider("saturation", Category.COLOR, g2Zh, g2En,
                "画面饱和度", "Color Saturation",
                "调整色彩鲜艳程度（50% 淡雅 ～ 100% 自然 ～ 150% 浓烈鲜艳）。",
                "Controls color vividness (50% muted, 100% natural, 150% vivid).",
                "saturation vivid color 饱和度 鲜艳 色彩",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.SATURATION), Setting.SATURATION.effectiveKey,
                50, 150, 2,
                () -> h.graphics().getOrDefault(Setting.SATURATION, 100),
                v -> h.saveGraphics(Map.of(Setting.SATURATION, v)),
                v -> v + "%",
                () -> h.graphics().isOverridden(Setting.SATURATION),
                () -> h.saveGraphics(Map.of(Setting.SATURATION, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "Saturation")));

        list.add(slider("contrast", Category.COLOR, g2Zh, g2En,
                "画面对比度", "Color Contrast",
                "调整亮部与暗部之间的反差力度（70% 柔和 ～ 100% 默认 ～ 130% 强烈对比）。",
                "Controls tonal contrast between highlights and shadows (70%-130%).",
                "contrast tone 对比度 反差",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.CONTRAST), Setting.CONTRAST.effectiveKey,
                70, 130, 2,
                () -> h.graphics().getOrDefault(Setting.CONTRAST, 100),
                v -> h.saveGraphics(Map.of(Setting.CONTRAST, v)),
                v -> v + "%",
                () -> h.graphics().isOverridden(Setting.CONTRAST),
                () -> h.saveGraphics(Map.of(Setting.CONTRAST, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "Contrast")));

        list.add(slider("color_temp", Category.COLOR, g2Zh, g2En,
                "画面色温", "Color Temperature",
                "调节画面冷暖倾向（6500K 中性，调高偏暖阳琥珀，调低偏清冷蓝调）。",
                "Adjusts color warmth (6500K neutral; higher is warmer, lower is cooler).",
                "temperature white balance warm cool 色温 冷暖 白平衡",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.COLOR_TEMP), Setting.COLOR_TEMP.effectiveKey,
                4500, 8500, 100,
                () -> h.graphics().getOrDefault(Setting.COLOR_TEMP, 6500),
                v -> h.saveGraphics(Map.of(Setting.COLOR_TEMP, v)),
                v -> v == 6500 ? txt(h, "6500K（中性）", "6500K (Neutral)")
                        : (v > 6500 ? v + "K " + txt(h, "暖", "Warm") : v + "K " + txt(h, "冷", "Cool")),
                () -> h.graphics().isOverridden(Setting.COLOR_TEMP),
                () -> h.saveGraphics(Map.of(Setting.COLOR_TEMP, FOLLOW)),
                () -> null,
                () -> {
                    String raw = h.effective().get("ColorTemp");
                    return raw == null ? null : raw + "K";
                }));

        String g3Zh = "镜头后处理特效", g3En = "Camera Post Effects";
        list.add(slider("bloom", Category.COLOR, g3Zh, g3En,
                "泛光 (Bloom) 强度", "Bloom Intensity",
                "控制火把、岩浆、阳光高光与灯笼周围的柔和光晕强度。0% 完全关闭泛光，100% 为默认。",
                "Controls glow halo around bright lights, lava, and sunlit highlights. 0% disables bloom.",
                "bloom glow halo glare 泛光 辉光 光晕 刺眼",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.BLOOM_INTENSITY), Setting.BLOOM_INTENSITY.effectiveKey,
                0, 200, 5,
                () -> h.graphics().getOrDefault(Setting.BLOOM_INTENSITY, 100),
                v -> h.saveGraphics(Map.of(Setting.BLOOM_INTENSITY, v)),
                v -> v == 0 ? off(h) : v + "%",
                () -> h.graphics().isOverridden(Setting.BLOOM_INTENSITY),
                () -> h.saveGraphics(Map.of(Setting.BLOOM_INTENSITY, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "BloomIntensity")));

        list.add(slider("vignette", Category.COLOR, g3Zh, g3En,
                "镜头暗角 (Vignette)", "Lens Vignette",
                "控制画面四角微微压暗的电影感暗角强度。0% 关闭暗角，40% 为 UE 默认。",
                "Subtle darkening toward screen corners. 0% disables vignette; 40% is Unreal default.",
                "vignette corner dark lens 暗角 镜头",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, true,
                Set.of(Setting.VIGNETTE_INTENSITY), Setting.VIGNETTE_INTENSITY.effectiveKey,
                0, 100, 5,
                () -> h.graphics().getOrDefault(Setting.VIGNETTE_INTENSITY, 40),
                v -> h.saveGraphics(Map.of(Setting.VIGNETTE_INTENSITY, v)),
                v -> v == 0 ? off(h) : v + "%",
                () -> h.graphics().isOverridden(Setting.VIGNETTE_INTENSITY),
                () -> h.saveGraphics(Map.of(Setting.VIGNETTE_INTENSITY, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "VignetteIntensity")));

        list.add(slider("motion_blur", Category.COLOR, g3Zh, g3En,
                "动态模糊", "Motion Blur",
                "快速转头或高速飞行时的镜头运动模糊效果（默认关闭，晕 3D 玩家建议保持关闭）。",
                "Camera motion blur during rapid turns or flight (off by default).",
                "motion blur camera 3d 动态模糊 运动模糊 晕",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, false,
                Set.of(Setting.MOTION_BLUR), Setting.MOTION_BLUR.effectiveKey,
                0, 100, 10,
                () -> h.graphics().getOrDefault(Setting.MOTION_BLUR, 0),
                v -> h.saveGraphics(Map.of(Setting.MOTION_BLUR, v)),
                v -> v == 0 ? off(h) : v + "%",
                () -> h.graphics().isOverridden(Setting.MOTION_BLUR),
                () -> h.saveGraphics(Map.of(Setting.MOTION_BLUR, FOLLOW)),
                () -> null,
                () -> reportPercentInt(h, "MotionBlur")));
    }

    // -------------------------------------------------------------------------
    // 6. MATERIALS & SURFACE
    // -------------------------------------------------------------------------
    private static void addMaterials(List<OptionEntry> list, Host h) {
        String g1Zh = "自动法线与贴图凹凸（原版 / 普通资源包）", g1En = "Automatic Texture Relief";
        list.add(cycle("relief_preset", Category.MATERIALS, g1Zh, g1En,
                "自动贴图凹凸预设", "Auto Relief Preset",
                "为缺少 LabPBR 法线贴图的原版方块自动生成立体凹凸（如圆石、木板、砖块）。修改后点「完成」将重载资源包。",
                "Generates normal-map relief for opaque textures lacking LabPBR normal maps. Reloads resources on Done.",
                "normal map bump relief pbr labpbr 法线 凹凸 立体 材质",
                Impact.LOW, ApplyTiming.RELOAD_PACKS, Persistence.KEPT_ON_PRESET, false, Set.of(), null,
                List.of(0, 1, 2, 3),
                () -> inferReliefPreset(h),
                v -> applyReliefPreset(h, v),
                v -> {
                    int detected = inferReliefPreset(h);
                    if (detected == -1) return txt(h, "自定义", "Custom");
                    return switch (v) {
                        case 0 -> off(h);
                        case 1 -> txt(h, "轻微凹凸", "Subtle");
                        case 2 -> txt(h, "标准凹凸", "Standard");
                        default -> txt(h, "深邃立体", "Deep Relief");
                    };
                },
                () -> h.bridge().gradientNormals() != BridgeSettings.Toggle.STARTUP
                        || !h.bridge().relief().equals(TerrainReliefSettings.DEFAULT),
                () -> h.saveBridge(h.bridge().withGradientNormalsAndRelief(
                        BridgeSettings.Toggle.STARTUP, TerrainReliefSettings.DEFAULT)),
                () -> null, () -> null));

        list.add(slider("relief_strength", Category.MATERIALS, g1Zh, g1En,
                "凹凸强度", "Relief Strength",
                "控制自动法线的深度幅度（0%–200%，默认 100%）。",
                "Controls generated normal-map depth (0%-200%, default 100%).",
                "relief strength bump depth 凹凸 强度 法线",
                Impact.NONE, ApplyTiming.RELOAD_PACKS, Persistence.KEPT_ON_PRESET, false, false, Set.of(), null,
                0, TerrainReliefSettings.MAX_STRENGTH_PERCENT, 5,
                () -> h.bridge().relief().strengthPercent(),
                v -> h.saveBridge(h.bridge().withGradientNormalsAndRelief(
                        v > 0 ? BridgeSettings.Toggle.ON : BridgeSettings.Toggle.OFF,
                        h.bridge().relief().withStrength(v))),
                v -> v + "%",
                () -> h.bridge().relief().strengthPercent() != TerrainReliefSettings.DEFAULT.strengthPercent(),
                () -> h.saveBridge(h.bridge().withRelief(
                        h.bridge().relief().withStrength(TerrainReliefSettings.DEFAULT.strengthPercent()))),
                () -> !isReliefEnabled(h) ? txt(h, "先在上方启用「自动贴图凹凸」", "Enable Auto Relief above first") : null,
                () -> null));

        list.add(slider("relief_threshold", Category.MATERIALS, g1Zh, g1En,
                "弱色差滤除阈值", "Contrast Noise Threshold",
                "提高阈值会滤掉贴图上细小的杂色起伏，让大块砖缝和木纹更干净（默认 2.5%）。",
                "Higher values ignore subtle color noise so brick seams and planks look cleaner (default 2.5%).",
                "relief threshold noise contrast 色差 阈值 噪点",
                Impact.NONE, ApplyTiming.RELOAD_PACKS, Persistence.KEPT_ON_PRESET, false, false, Set.of(), null,
                0, TerrainReliefSettings.MAX_THRESHOLD_TENTHS_PERCENT, 1,
                () -> h.bridge().relief().thresholdTenthsPercent(),
                v -> h.saveBridge(h.bridge().withRelief(h.bridge().relief().withThreshold(v))),
                v -> String.format(Locale.ROOT, "%.1f%%", v / 10.0),
                () -> h.bridge().relief().thresholdTenthsPercent() != TerrainReliefSettings.DEFAULT.thresholdTenthsPercent(),
                () -> h.saveBridge(h.bridge().withRelief(
                        h.bridge().relief().withThreshold(TerrainReliefSettings.DEFAULT.thresholdTenthsPercent()))),
                () -> !isReliefEnabled(h) ? txt(h, "先在上方启用「自动贴图凹凸」", "Enable Auto Relief above first") : null,
                () -> null));

        list.add(slider("relief_tilt", Category.MATERIALS, g1Zh, g1En,
                "最大法线倾角", "Maximum Normal Tilt",
                "限制生成法线相对原始方块表面的最大倾斜角度（5°–45°，默认 25°）。",
                "Clamps maximum generated normal angle relative to the flat face (5°-45°, default 25°).",
                "relief tilt angle normal 倾角 角度 法线",
                Impact.NONE, ApplyTiming.RELOAD_PACKS, Persistence.KEPT_ON_PRESET, false, false, Set.of(), null,
                TerrainReliefSettings.MIN_TILT_DEGREES, TerrainReliefSettings.MAX_TILT_DEGREES, 1,
                () -> h.bridge().relief().maxTiltDegrees(),
                v -> h.saveBridge(h.bridge().withRelief(h.bridge().relief().withMaxTilt(v))),
                v -> v + "°",
                () -> h.bridge().relief().maxTiltDegrees() != TerrainReliefSettings.DEFAULT.maxTiltDegrees(),
                () -> h.saveBridge(h.bridge().withRelief(
                        h.bridge().relief().withMaxTilt(TerrainReliefSettings.DEFAULT.maxTiltDegrees()))),
                () -> !isReliefEnabled(h) ? txt(h, "先在上方启用「自动贴图凹凸」", "Enable Auto Relief above first") : null,
                () -> null));

        String g2Zh = "方块几何与纹理清晰度", g2En = "Geometry & Texture Filtering";
        list.add(cycle("connected_glass", Category.MATERIALS, g2Zh, g2En,
                "无缝连接玻璃", "Connected Glass",
                "自动消除相邻原版玻璃和染色玻璃之间的边框接缝，使落地窗与玻璃幕墙更加通透。关闭则保留原版每格边框。",
                "Seamlessly merges adjacent vanilla glass and stained glass panes/blocks without inner borders.",
                "glass connected ctm seamless 玻璃 无缝 连接 边框",
                Impact.NONE, ApplyTiming.RELOAD_WORLD, Persistence.KEPT_ON_PRESET, false, Set.of(), null,
                List.of(1, 0),
                () -> h.bridge().connectedGlass() ? 1 : 0,
                v -> h.saveBridge(h.bridge().withConnectedGlass(v == 1)),
                v -> onOff(h, v),
                () -> !h.bridge().connectedGlass(),
                () -> h.saveBridge(h.bridge().withConnectedGlass(true)),
                () -> null, () -> null));

        list.add(cycle("cull_inner_leaves", Category.MATERIALS, g2Zh, g2En,
                "树叶内部面剔除与免阴影", "Inner Leaf Culling & Shadow Skip",
                "剔除树冠深层与奇数层内部树叶面，并让保留的内部树叶面不再投射阴影（仍正常接收外壳阴影），在不透明树叶光追模式下同步移出光追结构。可显著减少森林图元与树冠叠影伪影。默认关闭。",
                "Thins interior leaf-to-leaf faces and skips shadow casting (and opaque RT BLAS) on retained inner canopy faces while keeping outer shell shadows. Off by default.",
                "leaves foliage cull shadow tree canopy overdraw 树叶 剔除 阴影 树冠 内部 性能",
                Impact.MEDIUM, ApplyTiming.RELOAD_WORLD, Persistence.KEPT_ON_PRESET, false, Set.of(), null,
                List.of(0, 1),
                () -> h.bridge().cullInnerLeaves() ? 1 : 0,
                v -> h.saveBridge(h.bridge().withCullInnerLeaves(v == 1)),
                v -> onOff(h, v),
                () -> h.bridge().cullInnerLeaves(),
                () -> h.saveBridge(h.bridge().withCullInnerLeaves(false)),
                () -> null, () -> null));

        var opts = h.minecraft().options;
        list.add(slider("vanilla_mipmap", Category.MATERIALS, g2Zh, g2En,
                "多级纹理 (Mipmap)", "Mipmap Levels",
                "同步 Minecraft 多级纹理层级，减少远处方块纹理的闪烁和摩尔纹。修改后退出将重载贴图。",
                "Synced with Minecraft mipmap levels to eliminate shimmering on distant blocks.",
                "mipmap texture alias shimmer 多级纹理 闪烁 摩尔纹",
                Impact.NONE, ApplyTiming.RELOAD_PACKS, Persistence.VANILLA_SYNC, false, false, Set.of(), null,
                0, 4, 1,
                () -> opts.mipmapLevels().get(),
                v -> { opts.mipmapLevels().set(v); h.saveVanillaOptions(); },
                v -> v == 0 ? off(h) : Integer.toString(v),
                () -> false, () -> { opts.mipmapLevels().set(4); h.saveVanillaOptions(); },
                () -> null, () -> null));

        list.add(cycle("vanilla_filtering", Category.MATERIALS, g2Zh, g2En,
                "纹理过滤模式", "Texture Filtering",
                "控制 UE 地形贴图采样过滤模式。默认开启「各向异性过滤」，可在斜视或远观树叶、长路与砖缝时保持清晰。",
                "Controls UE terrain atlas filtering. Anisotropic is enabled by default to keep oblique foliage and brick seams sharp.",
                "anisotropic filtering rgss texture 纹理过滤 各向异性 砖缝 树叶",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, Set.of(), null,
                List.of(0, 1, 2),
                () -> h.bridge().terrainFiltering().wireValue,
                v -> h.saveBridge(h.bridge().withTerrainFiltering(BridgeSettings.TerrainFiltering.fromWire(v))),
                v -> switch (v) {
                    case 1 -> "RGSS";
                    case 2 -> txt(h, "各向异性过滤", "Anisotropic");
                    default -> off(h);
                },
                () -> h.bridge().terrainFiltering() != BridgeSettings.DEFAULT_TERRAIN_FILTERING,
                () -> h.saveBridge(h.bridge().withTerrainFiltering(BridgeSettings.DEFAULT_TERRAIN_FILTERING)),
                () -> null, () -> null));

        list.add(cycle("vanilla_aniso", Category.MATERIALS, g2Zh, g2En,
                "各向异性等级", "Anisotropic Level",
                "UE 支持 2×、4×、8× 各向异性地形采样过滤（默认 8×）。",
                "Unreal terrain anisotropic sampling factor (2x, 4x, or 8x; default 8x).",
                "anisotropic 2x 4x 8x 各向异性 等级",
                Impact.LOW, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false, Set.of(), null,
                List.of(1, 2, 3),
                () -> Integer.numberOfTrailingZeros(h.bridge().terrainAnisotropy()),
                v -> h.saveBridge(h.bridge().withTerrainAnisotropy(1 << BridgeMath.clamp(v, 1, 3))),
                v -> (1 << v) + "×",
                () -> h.bridge().terrainAnisotropy() != BridgeSettings.DEFAULT_TERRAIN_ANISOTROPY,
                () -> h.saveBridge(h.bridge().withTerrainAnisotropy(BridgeSettings.DEFAULT_TERRAIN_ANISOTROPY)),
                () -> h.bridge().terrainFiltering() != BridgeSettings.TerrainFiltering.ANISOTROPIC
                        ? txt(h, "需先将「纹理过滤模式」设为各向异性", "Set Texture Filtering to Anisotropic first") : null,
                () -> null));
    }

    // -------------------------------------------------------------------------
    // 7. PHOTO, INTERFACE & EXPERT
    // -------------------------------------------------------------------------
    private static void addPhotoAndAdvanced(List<OptionEntry> list, Host h) {
        String g1Zh = "路径追踪摄影（游戏中按 Ctrl + Home）", g1En = "Path-Traced Photography (Ctrl + Home)";
        list.add(action("photo_capture_now", Category.PHOTO_ADVANCED, g1Zh, g1En,
                "立即拍摄路径追踪照片", "Capture Path-Traced Photo Now",
                "关闭设置界面并定格当前机位，使用 UE5 硬件路径追踪渲染一张无 HUD 的影视级高清静帧。",
                "Closes menus and renders a HUD-free offline path-traced photo from the current camera pose.",
                "photo capture screenshot path tracing 拍照 截图 路径追踪 摄影",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.ACTION, false,
                () -> {
                    try {
                        h.graphics().triggerPhotoCapture();
                        h.closeForPhoto();
                    } catch (IOException e) {
                        h.notifyError("无法触发拍照", "Could not trigger photo capture", e);
                    }
                },
                () -> {
                    if (h.minecraft().level == null) return txt(h, "进入存档世界后才可拍摄照片", "Load into a world first");
                    if (isRayTracingUnavailable(h)) return txt(h, "路径追踪拍照需要 DX12 SM6 硬件光追", "Requires DX12 SM6 hardware ray tracing");
                    return null;
                }));

        list.add(action("photo_open_dir", Category.PHOTO_ADVANCED, g1Zh, g1En,
                "打开照片文件夹", "Open Photos Folder",
                "在系统文件管理器中打开路径追踪照片保存目录。",
                "Opens the PathTracing screenshot output directory in Explorer.",
                "folder directory screenshot photo 文件夹 目录 照片",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.ACTION, false,
                () -> {
                    try {
                        Path dir = BridgeGraphicsSettings.photoDirectory();
                        Files.createDirectories(dir);
                        McWindow.open(dir);
                    } catch (IOException e) {
                        h.notifyError("无法打开照片文件夹", "Could not open photo folder", e);
                    }
                }, () -> null));

        list.add(cycle("photo_res", Category.PHOTO_ADVANCED, g1Zh, g1En,
                "照片分辨率（长边）", "Photo Resolution (Long Edge)",
                "离线路径追踪照片的输出长边像素，自动保持当前窗口纵横比（默认 2560）。",
                "Long-edge resolution in pixels for path-traced photos, preserving camera aspect ratio.",
                "photo resolution 1080p 2k 4k 分辨率 照片 像素",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.PHOTO_LONG_EDGE), Setting.PHOTO_LONG_EDGE.effectiveKey,
                List.of(FOLLOW, 1920, 2560, 3200, 3840),
                () -> h.graphics().get(Setting.PHOTO_LONG_EDGE),
                v -> h.saveGraphics(Map.of(Setting.PHOTO_LONG_EDGE, v)),
                v -> switch (v) {
                    case FOLLOW -> txt(h, "默认 (2K · 2560)", "Default (2560)");
                    case 1920 -> "1080p (1920)";
                    case 2560 -> "2K (2560)";
                    case 3200 -> "3K (3200)";
                    default -> "4K (3840)";
                },
                () -> h.graphics().isOverridden(Setting.PHOTO_LONG_EDGE),
                () -> h.saveGraphics(Map.of(Setting.PHOTO_LONG_EDGE, FOLLOW)),
                () -> null, () -> h.effective().get("mcue.Photo.LongEdge")));

        list.add(cycle("photo_samples", Category.PHOTO_ADVANCED, g1Zh, g1En,
                "路径追踪采样数", "Path Tracing Samples",
                "每像素路径追踪采样次数。采样越多噪点越少、材质与光影越细腻，但渲染耗时线性增加。",
                "Samples per pixel for offline path tracing. More samples reduce noise at longer render times.",
                "photo samples spp path tracing 采样 噪点 路径追踪",
                Impact.EXTREME, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.PHOTO_SAMPLES), Setting.PHOTO_SAMPLES.effectiveKey,
                List.of(FOLLOW, 64, 128, 256, 512, 1024),
                () -> h.graphics().get(Setting.PHOTO_SAMPLES),
                v -> h.saveGraphics(Map.of(Setting.PHOTO_SAMPLES, v)),
                v -> switch (v) {
                    case FOLLOW -> txt(h, "默认 (256)", "Default (256)");
                    case 64 -> txt(h, "快速 (64)", "Fast (64)");
                    case 128 -> txt(h, "均衡 (128)", "Balanced (128)");
                    case 256 -> txt(h, "标准 (256)", "Standard (256)");
                    case 512 -> txt(h, "精细 (512)", "High (512)");
                    default -> txt(h, "极致 (1024)", "Ultra (1024)");
                },
                () -> h.graphics().isOverridden(Setting.PHOTO_SAMPLES),
                () -> h.saveGraphics(Map.of(Setting.PHOTO_SAMPLES, FOLLOW)),
                () -> null, () -> h.effective().get("mcue.Photo.Samples")));

        list.add(cycle("photo_exr", Category.PHOTO_ADVANCED, g1Zh, g1En,
                "同时保存线性 HDR (.exr)", "Also Save Linear HDR (.exr)",
                "关闭后仅保存常规 sRGB PNG 图片，可大幅节省磁盘空间；开启则额外输出供后期调色用的 EXR 原片。",
                "Disable to save PNG only and save disk space. Enable to also export linear HDR .exr for grading.",
                "photo exr hdr png format 格式 空间",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.PHOTO_SAVE_EXR), Setting.PHOTO_SAVE_EXR.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.PHOTO_SAVE_EXR),
                v -> h.saveGraphics(Map.of(Setting.PHOTO_SAVE_EXR, v)),
                v -> v == FOLLOW ? txt(h, "默认（PNG + EXR）", "Default (PNG + EXR)")
                        : (v == 1 ? txt(h, "PNG + EXR", "PNG + EXR") : txt(h, "仅 PNG（省空间）", "PNG Only")),
                () -> h.graphics().isOverridden(Setting.PHOTO_SAVE_EXR),
                () -> h.saveGraphics(Map.of(Setting.PHOTO_SAVE_EXR, FOLLOW)),
                () -> null, () -> reportRawOnOff(h, "mcue.Photo.SaveExr")));

        list.add(cycle("photo_denoiser", Category.PHOTO_ADVANCED, g1Zh, g1En,
                "路径追踪 AI 降噪", "Path Tracing Denoiser",
                "自动消除低中采样下的光线追踪噪点（推荐保持开启）。",
                "Removes Monte Carlo ray-tracing noise in captured photos (recommended).",
                "photo denoiser noise 降噪 噪点",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                Set.of(Setting.PHOTO_DENOISER), Setting.PHOTO_DENOISER.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.PHOTO_DENOISER),
                v -> h.saveGraphics(Map.of(Setting.PHOTO_DENOISER, v)),
                v -> v == FOLLOW ? txt(h, "默认（开）", "Default (On)") : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.PHOTO_DENOISER),
                () -> h.saveGraphics(Map.of(Setting.PHOTO_DENOISER, FOLLOW)),
                () -> null, () -> reportRawOnOff(h, "mcue.Photo.Denoiser")));

        String g2Zh = "界面与性能监控", g2En = "Overlay & HUD";
        if (FabricLoader.getInstance().isDevelopmentEnvironment()) {
            list.add(cycle("debug_overlay", Category.PHOTO_ADVANCED, g2Zh, g2En,
                    "右上角 UE 性能浮窗", "UE Performance Overlay",
                    "设置开发版 UE 浮窗的显示状态。按 F8 可临时切换。",
                    "Sets the performance overlay visibility in development builds. Press F8 to toggle it temporarily.",
                    "fps overlay debug panel f8 性能 浮窗 监控 帧率显示",
                    Impact.NONE, ApplyTiming.INSTANT, Persistence.KEPT_ON_PRESET, false,
                    Set.of(Setting.DEBUG_OVERLAY), null,
                    List.of(1, 0),
                    () -> {
                        int ov = h.graphics().get(Setting.DEBUG_OVERLAY);
                        if (ov != FOLLOW) return ov;
                        return h.bridge().debugPanel() == BridgeSettings.Toggle.OFF ? 0 : 1;
                    },
                    v -> {
                        h.saveBridge(h.bridge().withDebugPanel(
                                v == 1 ? BridgeSettings.Toggle.ON : BridgeSettings.Toggle.OFF));
                        h.saveGraphics(Map.of(Setting.DEBUG_OVERLAY, v));
                    },
                    v -> onOff(h, v),
                    () -> h.bridge().debugPanel() != BridgeSettings.Toggle.STARTUP,
                    () -> {
                        h.saveBridge(h.bridge().withDebugPanel(BridgeSettings.Toggle.STARTUP));
                        h.saveGraphics(Map.of(Setting.DEBUG_OVERLAY, 1));
                    },
                    () -> null, () -> null));
        }

        String g3Zh = "配置档案管理", g3En = "Configuration Profiles";
        list.add(action("profile_export", Category.PHOTO_ADVANCED, g3Zh, g3En,
                "导出当前配置档案", "Export Current Profile",
                "将当前的画质档、所有详细设置与偏好保存为独立配置文件，方便备份或分享给其他玩家。",
                "Exports your current quality tier, graphics overrides, and visual preferences into voxglint-profiles.",
                "export save backup profile 导出 备份 分享 配置",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.ACTION, false,
                () -> {
                    try {
                        Path file = VoxGlintProfiles.exportProfile(h.quality(), h.graphics(), h.bridge());
                        h.notifyInfo("已导出配置：" + file.getFileName(), "Exported profile: " + file.getFileName());
                    } catch (IOException e) {
                        h.notifyError("导出配置失败", "Failed to export profile", e);
                    }
                }, () -> null));

        list.add(action("profile_import", Category.PHOTO_ADVANCED, g3Zh, g3En,
                "导入最新配置档案", "Import Latest Profile",
                "从 voxglint-profiles 文件夹中加载最近修改的 .properties 配置文件并立即应用。",
                "Loads and applies the most recently modified .properties file in voxglint-profiles.",
                "import load restore profile 导入 恢复 配置",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.ACTION, false,
                () -> {
                    try {
                        var res = VoxGlintProfiles.importLatestProfile(h.graphics());
                        if (res == null) {
                            h.notifyInfo("未找到可导入的配置文件", "No profile files found in voxglint-profiles");
                        } else {
                            h.setQuality(res.quality());
                            h.setBridge(res.bridgeSettings());
                            h.notifyInfo("已导入最新配置档案", "Imported latest profile");
                            h.rebuildList();
                        }
                    } catch (IOException e) {
                        h.notifyError("导入配置失败", "Failed to import profile", e);
                    }
                }, () -> null));

        list.add(action("profile_open_dir", Category.PHOTO_ADVANCED, g3Zh, g3En,
                "打开配置档案文件夹", "Open Profiles Folder",
                "打开 voxglint-profiles 文件夹以管理或拖入其他玩家分享的配置档案。",
                "Opens the voxglint-profiles directory in Explorer.",
                "folder profile directory 文件夹 配置",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.ACTION, false,
                () -> {
                    try {
                        Path dir = VoxGlintProfiles.directory();
                        Files.createDirectories(dir);
                        McWindow.open(dir);
                    } catch (IOException e) {
                        h.notifyError("无法打开配置目录", "Could not open profiles folder", e);
                    }
                }, () -> null));

        String g4Zh = "专家 / 引擎微调（高级用户）", g4En = "Expert / Engine Tuning";
        list.add(new OptionEntry("expert_fold", Category.PHOTO_ADVANCED, g4Zh, g4En,
                "引擎底层参数微调（11 项）", "Engine Low-Level Tuning (11 items)",
                "包含 TSR 历史倍率、不透明树叶光追几何、线程延迟、BLAS 光追区块粒度与精确光源预算等引擎内部参数（Lumen 与 CSM/VSM 详细参数已整合至「光照与阴影」页）。",
                "Exposes internal UE5 parameters: TSR history, opaque ray foliage, frame thread lag, BLAS region size, and light budgets (Lumen and CSM/VSM details are in Lighting & Shadows).",
                "expert advanced cvar blas history foliage thread lag 专家 高级 底层 引擎",
                Impact.NONE, ApplyTiming.INSTANT, Persistence.ACTION, ControlKind.FOLD_TOGGLE,
                false, false, Set.of(), null, 0, 1, 1, List.of(),
                () -> h.expertExpanded() ? 1 : 0,
                v -> { h.setExpertExpanded(v == 1); h.rebuildList(); },
                v -> v == 1 ? txt(h, "收起 ▲", "Collapse ▲") : txt(h, "展开 ▼", "Expand ▼"),
                () -> h.graphics().hasDomainOverrides(BridgeGraphicsSettings.Domain.EXPERT),
                () -> {}, () -> null, () -> null,
                () -> { h.setExpertExpanded(!h.expertExpanded()); h.rebuildList(); }));

        // Expert items (visible when expanded or when matched by search)
        addExpertItems(list, h, g4Zh, g4En);
    }

    private static void addExpertItems(List<OptionEntry> list, Host h, String gZh, String gEn) {
        list.add(slider("exp_history_scale", Category.PHOTO_ADVANCED, gZh, gEn,
                "TSR 历史缓冲分辨率", "TSR History Resolution",
                "历史缓冲相对输出分辨率的比例（100%–200%）。提高可减少运动鬼影，增加显存和 GPU 开销。",
                "TSR history buffer resolution relative to output (100%-200%). Higher improves motion stability at VRAM/GPU cost.",
                "tsr history buffer ghosting 历史 缓冲 鬼影",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true, false,
                Set.of(Setting.HISTORY_SCALE), Setting.HISTORY_SCALE.effectiveKey,
                100, 200, 10,
                () -> h.graphics().getOrDefault(Setting.HISTORY_SCALE,
                        macPerformance(h) ? effectiveInt(h, Setting.HISTORY_SCALE.effectiveKey, 150) : 100),
                v -> h.saveGraphics(Map.of(Setting.HISTORY_SCALE, v)),
                v -> h.graphics().isOverridden(Setting.HISTORY_SCALE) ? v + "%" : follow(h),
                () -> h.graphics().isOverridden(Setting.HISTORY_SCALE),
                () -> h.saveGraphics(Map.of(Setting.HISTORY_SCALE, FOLLOW)),
                () -> null, () -> reportPercentInt(h, "r.TSR.History.ScreenPercentage")));

        list.add(cycle("exp_opaque_ray_foliage", Category.PHOTO_ADVANCED, gZh, gEn,
                "不透明树叶光追几何", "Opaque Ray-Tracing Foliage",
                "在硬件光追 BLAS 中将树叶按不透明三角形处理，避免大量 Any-Hit 镂空测试以大幅提速（非 Hit Lighting 时默认开启）。",
                "Marks terrain foliage segments as opaque in RT BLAS to avoid expensive any-hit shaders (on by default except full Hit Lighting).",
                "opaque foliage raytracing blas anyhit leaves 树叶 不透明 光追 性能",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true,
                Set.of(Setting.HIGH_VISUAL_OPAQUE_FOLIAGE), Setting.HIGH_VISUAL_OPAQUE_FOLIAGE.effectiveKey,
                List.of(FOLLOW, 1, 0),
                () -> h.graphics().get(Setting.HIGH_VISUAL_OPAQUE_FOLIAGE),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_OPAQUE_FOLIAGE, v)),
                v -> v == FOLLOW ? follow(h) : onOff(h, v),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_OPAQUE_FOLIAGE),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_OPAQUE_FOLIAGE, FOLLOW)),
                () -> !isHardwareRtActive(h) ? txt(h, "需开启硬件光线追踪", "Requires Hardware Ray Tracing") : null,
                () -> reportRawOnOff(h, "mcue.HighVisual.OpaqueRayFoliage")));

        list.add(cycle("exp_one_frame_thread_lag", Category.PHOTO_ADVANCED, gZh, gEn,
                "帧同步模式", "Frame synchronization",
                "全同步等到 RHI 提交完成。RHI 并行在渲染线程完成后处理下一帧输入，让上一帧的提交继续。单帧缓冲允许渲染线程落后一帧，可能增加操作延迟。",
                "Full sync waits for RHI submission. RHI overlap waits for the render thread, then processes input during submission. One-frame buffering can add latency.",
                "one frame thread lag latency sync RHI 延迟 渲染线程 单帧缓冲 同步",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true,
                Set.of(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG), Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG.effectiveKey,
                List.of(FOLLOW, 0, 2, 1),
                () -> h.graphics().get(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG),
                v -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG, v)),
                v -> frameSyncName(h, v),
                () -> h.graphics().isOverridden(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG),
                () -> h.saveGraphics(Map.of(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG, FOLLOW)),
                () -> null,
                () -> {
                    String actual = h.effective().get(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG.effectiveKey);
                    if (actual == null) actual = h.effective().get("r.OneFrameThreadLag");
                    return switch (actual == null ? "" : actual) {
                        case "0", "1", "2" -> frameSyncName(h, Integer.parseInt(actual));
                        default -> null;
                    };
                }));

        list.add(cycle("exp_region_edge", Category.PHOTO_ADVANCED, gZh, gEn,
                "光追区块粒度 (Region / BLAS)", "RT Region Size (BLAS)",
                "改变地形常规绘制与光追 BLAS 共用的 Region 边长（默认 4×4）。2×2 可显著降低挖放方块时的局部 BLAS 重建卡顿，但在高视距下组件数更多。下次启动 UE 生效。",
                "Changes shared raster/BLAS region edge (default 4x4). 2x2 lowers edit rebuild stalls at more components. Applies after restart.",
                "region blas chunk edge stutter 区块 粒度 光追 重启",
                Impact.MEDIUM, ApplyTiming.RESTART_UE, Persistence.PRESET_CONTROLLED, true,
                Set.of(Setting.REGION_EDGE), Setting.REGION_EDGE.effectiveKey,
                List.of(FOLLOW, 1, 2, 4),
                () -> h.graphics().get(Setting.REGION_EDGE),
                v -> h.saveGraphics(Map.of(Setting.REGION_EDGE, v)),
                v -> v == FOLLOW ? follow(h) : v + "×" + v + (h.chinese() ? " 区块" : " chunks"),
                () -> h.graphics().isOverridden(Setting.REGION_EDGE),
                () -> h.saveGraphics(Map.of(Setting.REGION_EDGE, FOLLOW)),
                () -> null,
                () -> {
                    String raw = h.effective().get("RegionChunks");
                    return raw == null ? null : raw + "×" + raw;
                }));

        list.add(slider("exp_terrain_range", Category.PHOTO_ADVANCED, gZh, gEn,
                "地形光追半径", "Terrain Ray-Tracing Radius",
                "限制进入光追场景的地形水平半径（区块），普通可见视距不受影响。最左为跟随已加载地形。",
                "Limits horizontal radius (chunks) of terrain included in ray tracing without shrinking raster view distance.",
                "terrain range rt radius chunk 光追半径 地形",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true, false,
                Set.of(Setting.TERRAIN_RANGE), Setting.TERRAIN_RANGE.effectiveKey,
                0, 32, 1,
                () -> h.graphics().get(Setting.TERRAIN_RANGE) == FOLLOW ? 0 : h.graphics().get(Setting.TERRAIN_RANGE),
                v -> h.saveGraphics(Map.of(Setting.TERRAIN_RANGE, v <= 0 ? FOLLOW : v)),
                v -> v <= 0 ? txt(h, "跟随已加载地形", "Loaded Terrain") : v + (h.chinese() ? " 区块" : " chunks"),
                () -> h.graphics().isOverridden(Setting.TERRAIN_RANGE),
                () -> h.saveGraphics(Map.of(Setting.TERRAIN_RANGE, FOLLOW)),
                () -> !isHardwareRtActive(h) ? txt(h, "需开启硬件光线追踪", "Requires Hardware Ray Tracing") : null,
                () -> {
                    String raw = h.effective().get("mcue.RayTracing.TerrainRange");
                    return raw == null ? null : ("0".equals(raw) ? txt(h, "全部已加载", "All Loaded") : raw + (h.chinese() ? " 区块" : " chunks"));
                }));

        list.add(slider("exp_dynamic_range", Category.PHOTO_ADVANCED, gZh, gEn,
                "动态对象光追距离", "Dynamic RT Distance",
                "限制生物、箱子、掉落物等动态实体加入光追场景的距离（0–48 格；均衡 16 / 高 32 / 极高 36 / 电影级 48）。0 停用。",
                "Max distance in blocks for entities, chests, and items to enter ray tracing (0-48). 0 disables.",
                "dynamic entity raytracing distance 动态对象 实体 光追距离",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true, false,
                Set.of(Setting.DYNAMIC_RANGE), Setting.DYNAMIC_RANGE.effectiveKey,
                0, 48, 2,
                () -> h.graphics().getOrDefault(Setting.DYNAMIC_RANGE, effectiveInt(h, "DynamicRange", 32)),
                v -> h.saveGraphics(Map.of(Setting.DYNAMIC_RANGE, v)),
                v -> h.graphics().isOverridden(Setting.DYNAMIC_RANGE) ? (v == 0 ? off(h) : v + (h.chinese() ? " 格" : " blocks")) : follow(h),
                () -> h.graphics().isOverridden(Setting.DYNAMIC_RANGE),
                () -> h.saveGraphics(Map.of(Setting.DYNAMIC_RANGE, FOLLOW)),
                () -> !isHardwareRtActive(h) ? txt(h, "需开启硬件光线追踪", "Requires Hardware Ray Tracing") : null,
                () -> h.effective().get("DynamicRange")));

        list.add(slider("exp_dynamic_budget", Category.PHOTO_ADVANCED, gZh, gEn,
                "动态对象光追部件预算", "Dynamic RT Part Budget",
                "同时提交到硬件光追场景的最大动态部件数（0–256；均衡 32 / 高 96 / 极高 160 / 电影级 256）。",
                "Maximum dynamic object parts submitted to ray tracing simultaneously (0-256).",
                "dynamic budget parts rt 部件 预算",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true, false,
                Set.of(Setting.DYNAMIC_BUDGET), Setting.DYNAMIC_BUDGET.effectiveKey,
                0, 256, 8,
                () -> h.graphics().getOrDefault(Setting.DYNAMIC_BUDGET, effectiveInt(h, "DynamicBudget", 96)),
                v -> h.saveGraphics(Map.of(Setting.DYNAMIC_BUDGET, v)),
                v -> h.graphics().isOverridden(Setting.DYNAMIC_BUDGET) ? Integer.toString(v) : follow(h),
                () -> h.graphics().isOverridden(Setting.DYNAMIC_BUDGET),
                () -> h.saveGraphics(Map.of(Setting.DYNAMIC_BUDGET, FOLLOW)),
                () -> !isHardwareRtActive(h) ? txt(h, "需开启硬件光线追踪", "Requires Hardware Ray Tracing") : null,
                () -> h.effective().get("DynamicBudget")));

        list.add(cycle("exp_mega_samples", Category.PHOTO_ADVANCED, gZh, gEn,
                "MegaLights 每像素采样数", "MegaLights Samples / Pixel",
                "MegaLights 在每个降采样像素上取多少个直接光照样本。均衡 2，高/极高/电影级 4。可选 1、2 或 4。",
                "Direct lighting samples per downsampled pixel (Balanced 2, High/Ultra/Cinematic 4). Available values are 1, 2 and 4.",
                "megalights samples spp 采样",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true,
                Set.of(Setting.MEGA_LIGHT_SAMPLES), Setting.MEGA_LIGHT_SAMPLES.effectiveKey,
                List.of(FOLLOW, 1, 2, 4),
                () -> h.graphics().get(Setting.MEGA_LIGHT_SAMPLES),
                v -> h.saveGraphics(Map.of(Setting.MEGA_LIGHT_SAMPLES, v)),
                v -> v == FOLLOW ? follow(h) : Integer.toString(v),
                () -> h.graphics().isOverridden(Setting.MEGA_LIGHT_SAMPLES),
                () -> h.saveGraphics(Map.of(Setting.MEGA_LIGHT_SAMPLES, FOLLOW)),
                () -> !"1".equals(h.effective().get("MegaLights")) && !h.effective().isEmpty()
                        ? txt(h, "MegaLights 当前未激活", "MegaLights is currently inactive") : null,
                () -> h.effective().get("r.MegaLights.NumSamplesPerPixel")));

        list.add(slider("exp_mega_budget", Category.PHOTO_ADVANCED, gZh, gEn,
                "点光源精确上限（MegaLights）", "Exact Point Light Cap (MegaLights)",
                "MegaLights 路径下的最大动态点光源数量（0–2048）。",
                "Exact max dynamic block lights on the MegaLights path (0-2048).",
                "point light budget megalights 点光源 预算",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true, false,
                Set.of(Setting.MEGA_LIGHT_BUDGET), Setting.MEGA_LIGHT_BUDGET.effectiveKey,
                0, 2048, 64,
                () -> h.graphics().getOrDefault(Setting.MEGA_LIGHT_BUDGET, effectiveInt(h, "mcue.PointLights.Max", 2048)),
                v -> h.saveGraphics(Map.of(Setting.MEGA_LIGHT_BUDGET, v)),
                v -> h.graphics().isOverridden(Setting.MEGA_LIGHT_BUDGET) ? Integer.toString(v) : follow(h),
                () -> h.graphics().isOverridden(Setting.MEGA_LIGHT_BUDGET),
                () -> h.saveGraphics(Map.of(Setting.MEGA_LIGHT_BUDGET, FOLLOW)),
                () -> !"1".equals(h.effective().get("MegaLights")) && !h.effective().isEmpty()
                        ? txt(h, "当前未走 MegaLights 路径", "MegaLights path inactive") : null,
                () -> h.effective().get("mcue.PointLights.Max")));

        list.add(slider("exp_fallback_budget", Category.PHOTO_ADVANCED, gZh, gEn,
                "点光源精确上限（延迟回退）", "Exact Point Light Cap (Deferred)",
                "软件/光栅延迟路径下的最大动态点光源数量（0–128）。",
                "Exact max dynamic block lights on the deferred fallback path (0-128).",
                "point light budget deferred fallback 延迟 点光源 预算",
                Impact.HIGH, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true, false,
                Set.of(Setting.FALLBACK_LIGHT_BUDGET), Setting.FALLBACK_LIGHT_BUDGET.effectiveKey,
                0, 128, 4,
                () -> h.graphics().getOrDefault(Setting.FALLBACK_LIGHT_BUDGET,
                        macPerformance(h) ? effectiveInt(h, Setting.FALLBACK_LIGHT_BUDGET.effectiveKey, 128) : 48),
                v -> h.saveGraphics(Map.of(Setting.FALLBACK_LIGHT_BUDGET, v)),
                v -> h.graphics().isOverridden(Setting.FALLBACK_LIGHT_BUDGET) ? Integer.toString(v) : follow(h),
                () -> h.graphics().isOverridden(Setting.FALLBACK_LIGHT_BUDGET),
                () -> h.saveGraphics(Map.of(Setting.FALLBACK_LIGHT_BUDGET, FOLLOW)),
                () -> "1".equals(h.effective().get("MegaLights"))
                        ? txt(h, "当前正在使用 MegaLights，延迟上限未使用", "MegaLights active; deferred cap unused") : null,
                () -> h.effective().get("mcue.PointLights.FallbackMax")));

        list.add(cycle("exp_fog_grid_exact", Category.PHOTO_ADVANCED, gZh, gEn,
                "体积雾精确体素格宽", "Exact Volumetric Fog Grid",
                "格宽越小，雾气越精细。纯光栅下按局部低云和 P3 瀑布水雾的需要使用雾格。设为 0 关闭体积雾和局部低云。",
                "Smaller cells give finer fog. Raster uses the grid for local low clouds and P3 waterfall mist as needed. Zero disables volumetric fog and local low clouds.",
                "fog grid pixel size froxel 体积雾 格宽",
                Impact.MEDIUM, ApplyTiming.INSTANT, Persistence.PRESET_CONTROLLED, true,
                Set.of(Setting.FOG_GRID), Setting.FOG_GRID.effectiveKey,
                List.of(FOLLOW, 0, 4, 8, 12, 16, 24, 32),
                () -> h.graphics().get(Setting.FOG_GRID),
                v -> h.saveGraphics(Map.of(Setting.FOG_GRID, v)),
                v -> v == FOLLOW ? follow(h) : (v == 0 ? off(h) : v + " px"),
                () -> h.graphics().isOverridden(Setting.FOG_GRID),
                () -> h.saveGraphics(Map.of(Setting.FOG_GRID, FOLLOW)),
                () -> null,
                () -> reportFogGrid(h.effective(), h.chinese())));
    }

    // -------------------------------------------------------------------------
    // Composite Preset Mappers
    // -------------------------------------------------------------------------
    static int presetIndex(BridgeQuality quality) {
        return VoxGlintPresetPolicy.presetIndex(quality);
    }

    // Auto can resolve to the lightweight Performance tier. Only the explicit Mac
    // choice borrows Cinematic visuals, and its preset ID and raster path stay unchanged.
    static boolean macPerformance(BridgeQuality requested, boolean mac, Map<String, String> effective) {
        return VoxGlintPresetPolicy.macPerformance(requested, mac, effective);
    }

    private static boolean macPerformance(Host h) {
        return macPerformance(h.quality(), Platform.isMac(), h.effective());
    }

    static BridgeQuality presetFromIndex(int index) {
        return VoxGlintPresetPolicy.presetFromIndex(index);
    }

    static String qualityName(BridgeQuality quality, boolean zh) {
        return switch (quality) {
            case Performance -> zh ? "性能" : "Performance";
            case Balanced -> zh ? "均衡" : "Balanced";
            case High -> zh ? "高" : "High";
            case Ultra -> zh ? "极高" : "Ultra";
            case Cinematic -> zh ? "电影级" : "Cinematic";
            case RasterHigh -> zh ? "纯光栅高" : "Raster High";
            case Startup -> zh ? "自动" : "Auto";
        };
    }

    private static int inferBlockLightTier(Host h) {
        return VoxGlintPresetPolicy.inferBlockLightTier(h.graphics());
    }

    private static void applyBlockLightTier(Host h, int tier) {
        h.saveGraphics(VoxGlintPresetPolicy.blockLightUpdates(tier));
    }

    private static int inferWaterPreset(Host h) {
        return VoxGlintPresetPolicy.inferWaterPreset(h.graphics());
    }

    private static void applyWaterPreset(Host h, int preset) {
        h.saveGraphics(VoxGlintPresetPolicy.waterUpdates(preset));
    }

    static int inferColorStyle(Host h) {
        return inferColorStyle(
                h.graphics().getOrDefault(Setting.SATURATION, 100),
                h.graphics().getOrDefault(Setting.CONTRAST, 100),
                h.graphics().getOrDefault(Setting.COLOR_TEMP, 6500));
    }

    static int inferColorStyle(int sat, int con, int temp) {
        return VoxGlintPresetPolicy.inferColorStyle(sat, con, temp);
    }

    private static void applyColorStyle(Host h, int style) {
        h.saveGraphics(VoxGlintPresetPolicy.colorUpdates(style));
    }

    static int inferReliefPreset(Host h) {
        if (!isReliefEnabled(h)) return 0;
        var r = h.bridge().relief();
        if (r.strengthPercent() == 60 && r.thresholdTenthsPercent() == 30 && r.maxTiltDegrees() == 18) return 1;
        if (r.equals(TerrainReliefSettings.DEFAULT)) return 2;
        if (r.strengthPercent() == 150 && r.thresholdTenthsPercent() == 15 && r.maxTiltDegrees() == 35) return 3;
        return -1;
    }

    private static void applyReliefPreset(Host h, int preset) {
        BridgeSettings b = h.bridge();
        switch (preset) {
            case 0 -> h.saveBridge(b.withGradientNormalsAndRelief(BridgeSettings.Toggle.OFF, b.relief()));
            case 1 -> h.saveBridge(b.withGradientNormalsAndRelief(BridgeSettings.Toggle.ON, new TerrainReliefSettings(60, 30, 18)));
            case 2 -> h.saveBridge(b.withGradientNormalsAndRelief(BridgeSettings.Toggle.ON, TerrainReliefSettings.DEFAULT));
            default -> h.saveBridge(b.withGradientNormalsAndRelief(BridgeSettings.Toggle.ON, new TerrainReliefSettings(150, 15, 35)));
        }
    }

    // -------------------------------------------------------------------------
    // Helpers & Formatters
    // -------------------------------------------------------------------------
    private static boolean isReliefEnabled(Host h) {
        return !h.bridge().effectiveRelief().equals(TerrainReliefSettings.DISABLED);
    }

    private static boolean isRayTracingUnavailable(Host h) {
        return "0".equals(h.effective().get("RayTracingAvailable"));
    }

    private static boolean isVoxelGiActive(Host h) {
        return "1".equals(h.effective().get("VoxelGi"));
    }

    private static boolean isSoftwarePath(Host h) {
        if (isVoxelGiActive(h)) return true;
        String active = h.effective().get("SoftwareLumen");
        return active == null ? h.graphics().get(Setting.HARDWARE_LIGHTING) == 2 : "1".equals(active);
    }

    private static boolean isRasterPath(Host h) {
        String hardware = h.effective().get("HWRT");
        if (hardware != null) {
            return "0".equals(hardware) && !isSoftwarePath(h);
        }
        int requested = h.graphics().get(Setting.HARDWARE_LIGHTING);
        return requested == 0 || (requested == FOLLOW
                && (h.quality() == BridgeQuality.Performance || h.quality() == BridgeQuality.RasterHigh));
    }

    private static boolean isHardwareRtActive(Host h) {
        return !isRasterPath(h) && !isSoftwarePath(h);
    }

    private static boolean isLumenGiActive(Host h) {
        if (isRasterPath(h)) return false;
        if (h.graphics().get(Setting.HARDWARE_GI) == 0) return false;
        return h.effective().isEmpty() || "1".equals(h.effective().get("LumenGi"));
    }

    private static boolean isLumenReflectionsActive(Host h) {
        if (isRasterPath(h)) return false;
        if (h.graphics().get(Setting.HARDWARE_REFLECTIONS) == 0) return false;
        return h.effective().isEmpty()
                || "1".equals(h.effective().get("LumenReflections"))
                || "1".equals(h.effective().get("HardReflections"));
    }

    private static boolean isHardwareReflectionsActive(Host h) {
        if (!isHardwareRtActive(h) || !isLumenReflectionsActive(h)) return false;
        int requested = h.graphics().get(Setting.REFLECTION_HARDWARE_TRACING);
        if (requested == 0) return false;
        if (h.effective().isEmpty()) {
            return requested == 1 || presetIndex(h.quality()) >= 2;
        }
        return "1".equals(h.effective().get("HardReflections"));
    }

    private static int activeShadowBackend(Host h) {
        int requested = h.graphics().get(Setting.HIGH_VISUAL_SHADOWS);
        if (requested != FOLLOW) return requested;
        if (!h.effective().isEmpty()) {
            String vsm = h.effective().get("r.Shadow.Virtual.Enable");
            if ("0".equals(vsm)) return 0;
            if ("1".equals(vsm)) {
                return "1".equals(h.effective().get("mcue.HighVisual.RigidTerrainShadowCache")) ? 1 : 2;
            }
        }
        int tier = presetIndex(h.quality());
        if (tier == 4 || macPerformance(h)) return 2;
        if (tier == 0 || tier == 3 || tier == 5 || isRasterPath(h)) return 1;
        return 0;
    }

    private static boolean isCsmActive(Host h) {
        return activeShadowBackend(h) == 0;
    }

    private static boolean isVsmActive(Host h) {
        return activeShadowBackend(h) != 0;
    }

    private static boolean isNativeVsmActive(Host h) {
        return activeShadowBackend(h) == 2;
    }

    private static boolean isCloudsDisabled(Host h) {
        int scale = h.graphics().get(Setting.CLOUD_SCALE);
        if (scale == 0) return true;
        if (scale > 0) return false;
        if (h.effective().isEmpty()) return h.quality() == BridgeQuality.Performance && !macPerformance(h);
        return "0".equals(h.effective().get("r.VolumetricCloud"));
    }

    private static boolean isWaterP3Disabled(Host h) {
        if (h.graphics().get(Setting.WATER_P3) == 0) return true;
        if (h.graphics().get(Setting.WATER_P3) == 1) return false;
        if (h.effective().isEmpty()) return presetIndex(h.quality()) <= 1 && !macPerformance(h);
        return "0".equals(h.effective().get("WaterP3"));
    }

    static boolean naturalWaterRestart(Map<String, String> effective, boolean missingHabitat) {
        // A forced-on session can start on Performance without the habitat capability.
        // Changing tiers cannot renegotiate it even if the profile bit remains on.
        return "1".equals(effective.get("NaturalWaterRestart"))
                || (missingHabitat && "1".equals(effective.get("NaturalWater"))
                && "1".equals(effective.get("mc.Water.Habitat")) && effectiveInt(effective, "VisualTier", 0) > 0);
    }

    static String reportFogGrid(Map<String, String> effective, boolean chinese) {
        // UE retains the grid size when disabled. Its availability alone does not imply visible fog.
        if ("0".equals(effective.get("r.VolumetricFog"))) return chinese ? "关闭" : "Off";
        String grid = effective.get("r.VolumetricFog.GridPixelSize");
        if (grid == null) return null;
        boolean localOnly = "0".equals(effective.get("HWRT")) && !"1".equals(effective.get("VoxelGi"))
                && !"1".equals(effective.get("LumenGi"));
        return grid + " px" + (localOnly ? (chinese ? " · 局部按需" : " · Local, as needed") : "");
    }

    private static int effectiveInt(Host h, String key, int fallback) {
        return effectiveInt(h.effective(), key, fallback);
    }

    private static int effectiveInt(Map<String, String> effective, String key, int fallback) {
        String raw = effective.get(key);
        if (raw == null) return fallback;
        try {
            return (int) Math.round(Double.parseDouble(raw));
        } catch (NumberFormatException ignored) {
            return fallback;
        }
    }

    static String formatEv(int value) {
        int tenths = value - 20;
        String sign = tenths > 0 ? "+" : tenths < 0 ? "-" : "";
        int abs = Math.abs(tenths);
        return sign + (abs / 10) + "." + (abs % 10) + " EV";
    }

    private static String reportEffectiveQuality(Host h) {
        if (h.effective().isEmpty()) return null;
        BridgeQuality active = BridgeQuality.parse(h.effective().getOrDefault("QualityPreset", ""), null);
        String path = reportHwrt(h);
        return active == null ? path : qualityName(active, h.chinese()) + " · " + path;
    }

    private static String reportHwrt(Host h) {
        if (h.effective().isEmpty()) return null;
        if (isVoxelGiActive(h)) return txt(h, "软件光追（体素 DDA）", "Software RT (Voxel DDA)");
        if ("1".equals(h.effective().get("HWRT"))) {
            if ("1".equals(h.effective().get("r.Lumen.HardwareRayTracing.LightingMode"))) {
                return txt(h, "硬件光追（Lumen Hit Lighting）", "Hardware RT (Lumen Hit Lighting)");
            }
            if (!"1".equals(h.effective().get("HardGi")) && "1".equals(h.effective().get("LumenGi"))) {
                return txt(h, "硬件光追（混合软件 GI）", "Hardware RT (Hybrid SW GI)");
            }
            return txt(h, "硬件光追（Lumen Surface Cache）", "Hardware RT (Lumen Surface Cache)");
        }
        if ("1".equals(h.effective().get("SoftwareLumen"))) {
            return txt(h, "软件光追（Lumen）", "Software RT (Lumen)");
        }
        return txt(h, "光栅化（SSR + MC 补光）", "Raster (SSR + MC Fill)");
    }

    private static String reportAa(Host h) {
        String raw = h.effective().get("r.AntiAliasingMethod");
        if (raw == null) return null;
        return switch (raw) {
            case "4" -> "TSR";
            case "2" -> "TAA";
            case "1" -> "FXAA";
            case "0" -> off(h);
            default -> raw;
        };
    }

    private static final int[][] WINDOW_PRESETS = {
            {1280, 720},
            {1600, 900},
            {1920, 1080},
            {2560, 1440},
            {3840, 2160}
    };

    private static boolean hasRenderResolutionTarget(Host h) {
        return h.graphics().get(Setting.RENDER_RESOLUTION) > 0;
    }

    private static List<Integer> availableWindowPresets(Host h) {
        int maxW = Integer.MAX_VALUE;
        int maxH = Integer.MAX_VALUE;
        var display = McWindow.primaryDisplay();
        if (display != null) {
            maxW = display.width();
            maxH = display.height();
        }
        List<Integer> list = new ArrayList<>(WINDOW_PRESETS.length);
        for (int i = 0; i < WINDOW_PRESETS.length; i++) {
            if (i == 0 || (WINDOW_PRESETS[i][0] <= maxW && WINDOW_PRESETS[i][1] <= maxH)) {
                list.add(i + 1);
            }
        }
        return list;
    }

    private static int[] currentOutputSize(Host h) {
        String outRaw = h.effective().get("RenderOutput");
        if (outRaw != null && !outRaw.equals("0x0")) {
            int sep = outRaw.indexOf('x');
            if (sep > 0) {
                try {
                    int w = Integer.parseInt(outRaw.substring(0, sep));
                    int height = Integer.parseInt(outRaw.substring(sep + 1));
                    if (w > 0 && height > 0) {
                        return new int[] {w, height};
                    }
                } catch (NumberFormatException ignored) {}
            }
        }
        return new int[] {h.minecraft().getWindow().getWidth(), h.minecraft().getWindow().getHeight()};
    }

    private static int currentWindowPreset(Host h) {
        int[] cur = currentOutputSize(h);
        for (int i = 0; i < WINDOW_PRESETS.length; i++) {
            if (Math.abs(cur[0] - WINDOW_PRESETS[i][0]) <= 2 && Math.abs(cur[1] - WINDOW_PRESETS[i][1]) <= 2) {
                return i + 1;
            }
        }
        return 0;
    }

    private static String reportRenderScale(Host h) {
        String inRaw = h.effective().get("RenderInput");
        String outRaw = h.effective().get("RenderOutput");
        String scaleRaw = h.effective().get("r.ScreenPercentage");
        if (inRaw != null && outRaw != null && !inRaw.equals("0x0") && !outRaw.equals("0x0")) {
            String inFmt = inRaw.replace('x', '×');
            String outFmt = outRaw.replace('x', '×');
            String pctPart = "";
            if (scaleRaw != null && !"0".equals(scaleRaw)) {
                try {
                    int pct = (int) Math.round(Double.parseDouble(scaleRaw));
                    pctPart = " (" + pct + "%)";
                } catch (NumberFormatException ignored) {}
            }
            return inFmt + " → " + outFmt + pctPart;
        }
        if (scaleRaw == null) return null;
        if ("0".equals(scaleRaw)) return txt(h, "自动", "Auto");
        try {
            int pct = (int) Math.round(Double.parseDouble(scaleRaw));
            int outW = h.minecraft().getWindow().getWidth();
            int outH = h.minecraft().getWindow().getHeight();
            int inW = Math.max(1, Math.round(outW * pct / 100.0f));
            int inH = Math.max(1, Math.round(outH * pct / 100.0f));
            return pct + "% (" + inW + "×" + inH + ")";
        } catch (NumberFormatException ignored) {
            return scaleRaw + "%";
        }
    }

    private static String frameSyncName(Host h, int value) {
        return switch (value) {
            case 0 -> txt(h, "全同步", "Full sync");
            case 1 -> txt(h, "单帧缓冲", "One-frame buffer");
            case 2 -> txt(h, "RHI 并行", "RHI overlap");
            default -> txt(h, "默认（全同步）", "Default (full sync)");
        };
    }

    private static String reportRawOnOff(Host h, String key) {
        String raw = h.effective().get(key);
        if (raw == null) return null;
        return "0".equals(raw) ? off(h) : on(h);
    }

    private static String reportPercentInt(Host h, String key) {
        String raw = h.effective().get(key);
        return raw == null ? null : raw + "%";
    }

    private static String reportPercentFloat(Host h, String key) {
        String raw = h.effective().get(key);
        if (raw == null) return null;
        try {
            return Math.round(Double.parseDouble(raw) * 100.0) + "%";
        } catch (NumberFormatException ignored) {
            return raw;
        }
    }

    private static String txt(Host h, String zh, String en) { return h.chinese() ? zh : en; }

    private static String frameMultiplierLabel(Host host, int mode) {
        return switch (mode) {
            case FOLLOW -> txt(host, "默认（关闭）", "Default (Off)");
            case 0 -> off(host);
            case 7 -> txt(host, "动态", "Dynamic");
            case 8 -> txt(host, "自动", "Auto");
            default -> mode + "×";
        };
    }

    private static String follow(Host h) { return txt(h, "跟随画质档", "Follow Preset"); }
    private static String on(Host h) { return txt(h, "开启", "On"); }
    private static String off(Host h) { return txt(h, "关闭", "Off"); }
    private static String onOff(Host h, int v) { return v == 0 ? off(h) : on(h); }

    private static OptionEntry cycle(String id, Category cat, String gZh, String gEn,
                                     String nameZh, String nameEn, String descZh, String descEn, String keywords,
                                     Impact impact, ApplyTiming timing, Persistence persistence, boolean expertOnly,
                                     Set<Setting> backing, String effectiveKey, List<Integer> values,
                                     IntSupplier getter, IntConsumer setter, IntFunction<String> formatter,
                                     Supplier<Boolean> modified, Runnable resetter,
                                     Supplier<String> disabled, Supplier<String> reported) {
        return new OptionEntry(id, cat, gZh, gEn, nameZh, nameEn, descZh, descEn, keywords,
                impact, timing, persistence, ControlKind.CYCLE, expertOnly, false, backing, effectiveKey,
                0, 0, 1, values, getter, setter, formatter, modified, resetter, disabled, reported, null);
    }

    private static OptionEntry slider(String id, Category cat, String gZh, String gEn,
                                      String nameZh, String nameEn, String descZh, String descEn, String keywords,
                                      Impact impact, ApplyTiming timing, Persistence persistence,
                                      boolean expertOnly, boolean livePreview, Set<Setting> backing, String effectiveKey,
                                      int min, int max, int step,
                                      IntSupplier getter, IntConsumer setter, IntFunction<String> formatter,
                                      Supplier<Boolean> modified, Runnable resetter,
                                      Supplier<String> disabled, Supplier<String> reported) {
        return new OptionEntry(id, cat, gZh, gEn, nameZh, nameEn, descZh, descEn, keywords,
                impact, timing, persistence, ControlKind.SLIDER, expertOnly, livePreview, backing, effectiveKey,
                min, max, step, List.of(), getter, setter, formatter, modified, resetter, disabled, reported, null);
    }

    private static OptionEntry action(String id, Category cat, String gZh, String gEn,
                                      String nameZh, String nameEn, String descZh, String descEn, String keywords,
                                      Impact impact, ApplyTiming timing, Persistence persistence, boolean expertOnly,
                                      Runnable action, Supplier<String> disabled) {
        return new OptionEntry(id, cat, gZh, gEn, nameZh, nameEn, descZh, descEn, keywords,
                impact, timing, persistence, ControlKind.ACTION, expertOnly, false, Set.of(), null,
                0, 0, 1, List.of(), () -> 0, v -> {}, v -> "", () -> false, () -> {}, disabled, () -> null, action);
    }

    static Set<Setting> settingsForCategory(List<OptionEntry> all, Category category) {
        EnumSet<Setting> set = EnumSet.noneOf(Setting.class);
        for (OptionEntry entry : all) {
            if (entry.category == category) {
                for (Setting s : entry.backingSettings) {
                    if (s != Setting.WINDOW_RESIZE_REQUEST && s != Setting.PHOTO_TRIGGER) {
                        set.add(s);
                    }
                }
            }
        }
        return set;
    }

    static Component summaryButtonLabel(boolean chinese) {
        BridgeQuality q = BridgeQuality.read();
        BridgeGraphicsSettings g = BridgeGraphicsSettings.read();
        Map<String, String> eff = BridgeGraphicsSettings.effective();
        String base = chinese ? "VoxGlint 渲染设置" : "VoxGlint Settings";
        String tier = qualityName(presetFromIndex(presetIndex(q)), chinese);
        if (g.hasQualityOrExpertOverrides()) {
            tier = chinese ? "自定义" : "Custom";
        }
        String rt = "";
        if (!eff.isEmpty()) {
            if ("1".equals(eff.get("HWRT"))) {
                rt = chinese ? " · 硬件光追" : " · HWRT";
            } else if ("1".equals(eff.get("VoxelGi"))) {
                rt = chinese ? " · 体素 DDA" : " · Voxel DDA";
            } else if ("1".equals(eff.get("SoftwareLumen"))) {
                rt = chinese ? " · 软件 Lumen" : " · SW Lumen";
            } else {
                rt = chinese ? " · 光栅" : " · Raster";
            }
        }
        return Component.literal(base + " (" + tier + rt + ")…");
    }
}
