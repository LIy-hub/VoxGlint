package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.bytes.ByteArrayList;
import it.unimi.dsi.fastutil.longs.LongArrayList;
import java.lang.invoke.MethodHandle;
import java.util.Map;
import java.util.concurrent.CompletableFuture;

import static dev.minecraftue.bridge.ExternalLodProvider.Access.*;

final class DhLodAccess {
    private static final String PACKAGE = "com.seibel.distanthorizons.";
    final MethodHandle worldProxy;
    private final MethodHandle configs;
    private final MethodHandle graphics;
    private final MethodHandle maxHorizontalResolution;
    private final MethodHandle horizontalQuality;
    private final MethodHandle configValue;
    private final MethodHandle configDetail;
    private final MethodHandle configDistanceUnit;
    private final MethodHandle configQuadraticBase;
    final MethodHandle worldLoaded;
    final MethodHandle clientLevel;
    final MethodHandle unwrap;
    final MethodHandle getDhLevel;
    final MethodHandle getProvider;
    final MethodHandle repo;
    final MethodHandle range;
    final MethodHandle read;
    final MethodHandle addListener;
    final MethodHandle removeListener;
    final MethodHandle position;
    final MethodHandle mapping;
    final MethodHandle generation;
    final MethodHandle maxId;
    final MethodHandle block;
    final MethodHandle isAir;
    final MethodHandle biome;
    final MethodHandle biomeKey;
    final MethodHandle column;
    final MethodHandle canQueue;
    final MethodHandle allowed;
    final MethodHandle retrieve;
    final Class<?> updateListener;
    final Class<?> remoteProvider;

    DhLodAccess() throws ReflectiveOperationException {
        Class<?> delayed = type(PACKAGE + "api.DhApi$Delayed");
        Class<?> config = type(PACKAGE + "api.interfaces.config.IDhApiConfig");
        Class<?> graphicsConfig = type(PACKAGE + "api.interfaces.config.client.IDhApiGraphicsConfig");
        Class<?> value = type(PACKAGE + "api.interfaces.config.IDhApiConfigValue");
        Class<?> resolution = type(PACKAGE + "api.enums.config.EDhApiMaxHorizontalResolution");
        Class<?> quality = type(PACKAGE + "api.enums.config.EDhApiHorizontalQuality");
        Class<?> proxy = type(PACKAGE + "api.interfaces.world.IDhApiWorldProxy");
        Class<?> unsafe = type(PACKAGE + "api.interfaces.IDhApiUnsafeWrapper");
        Class<?> wrapped = type(PACKAGE + "core.wrapperInterfaces.world.ILevelWrapper");
        Class<?> level = type(PACKAGE + "core.level.IDhLevel");
        Class<?> provider = type(PACKAGE + "core.file.fullDatafile.V2.FullDataSourceProviderV2");
        Class<?> generated = type(PACKAGE + "core.file.fullDatafile.GeneratedFullDataSourceProvider");
        Class<?> data = type(PACKAGE + "core.dataObjects.fullData.sources.FullDataSourceV2");
        Class<?> repoType = type(PACKAGE + "core.sql.repo.FullDataSourceV2Repo");
        Class<?> ids = type(PACKAGE + "core.dataObjects.fullData.FullDataPointIdMap");
        Class<?> blockWrapper = type(PACKAGE + "api.interfaces.block.IDhApiBlockStateWrapper");
        Class<?> biomeWrapper = type(PACKAGE + "core.wrapperInterfaces.world.IBiomeWrapper");
        type(PACKAGE + "core.api.internal.ClientApi");
        updateListener = type(PACKAGE + "core.file.fullDatafile.IDataSourceUpdateListenerFunc");
        remoteProvider = type(PACKAGE + "core.file.fullDatafile.RemoteFullDataSourceProvider");
        worldProxy = field(delayed, "worldProxy", Object.class);
        configs = field(delayed, "configs", Object.class);
        graphics = virtual(config, "graphics", Object.class);
        maxHorizontalResolution = virtual(graphicsConfig, "maxHorizontalResolution", Object.class);
        horizontalQuality = virtual(graphicsConfig, "horizontalQuality", Object.class);
        configValue = virtual(value, "getValue", Object.class);
        configDetail = field(resolution, "detailLevel", byte.class, Object.class);
        configDistanceUnit = field(quality, "distanceUnitInBlocks", int.class, Object.class);
        configQuadraticBase = field(quality, "quadraticBase", double.class, Object.class);
        worldLoaded = virtual(proxy, "worldLoaded", boolean.class);
        clientLevel = virtual(proxy, "getSinglePlayerLevel", Object.class);
        unwrap = virtual(unsafe, "getWrappedMcObject", Object.class);
        getDhLevel = virtual(wrapped, "getDhLevel", Object.class);
        getProvider = virtual(level, "getFullDataProvider", Object.class);
        repo = field(provider, "repo", Object.class, Object.class);
        range = method(repoType, "getTimestampsForRange", Map.class,
                new Class<?>[]{byte.class, int.class, int.class, int.class, int.class},
                Object.class, byte.class, int.class, int.class, int.class, int.class);
        read = method(provider, "getAsync", CompletableFuture.class, new Class<?>[]{long.class}, Object.class, long.class);
        addListener = method(provider, "addDataSourceUpdateListener", void.class,
                new Class<?>[]{updateListener}, Object.class, Object.class);
        removeListener = method(provider, "removeDataSourceUpdateListener", void.class,
                new Class<?>[]{updateListener}, Object.class, Object.class);
        position = virtual(data, "getPos", long.class);
        mapping = field(data, "mapping", Object.class, Object.class);
        generation = field(data, "columnGenerationSteps", ByteArrayList.class, Object.class);
        maxId = virtual(ids, "getMaxValidId", int.class);
        block = method(ids, "getBlockStateWrapper", Object.class, new Class<?>[]{int.class}, Object.class, int.class);
        isAir = virtual(blockWrapper, "isAir", boolean.class);
        biome = method(ids, "getBiomeWrapper", Object.class, new Class<?>[]{int.class}, Object.class, int.class);
        biomeKey = virtual(biomeWrapper, "getSerialString", String.class);
        column = method(data, "getColumnAtRelPos", LongArrayList.class,
                new Class<?>[]{int.class, int.class}, Object.class, int.class, int.class);
        canQueue = method(generated, "canQueueRetrievalNow", boolean.class, new Class<?>[]{boolean.class},
                Object.class, boolean.class);
        allowed = method(provider, "isRetrievalAllowed", boolean.class, new Class<?>[]{long.class}, Object.class, long.class);
        retrieve = method(provider, "queuePositionForRetrieval", CompletableFuture.class,
                new Class<?>[]{Long.class}, Object.class, Long.class);
    }

    DhLodProvider.HorizontalQuality horizontalQuality() throws Throwable {
        Object config = (Object) configs.invokeExact();
        Object group = (Object) graphics.invokeExact(config);
        Object resolutionSetting = (Object) maxHorizontalResolution.invokeExact(group);
        Object qualitySetting = (Object) horizontalQuality.invokeExact(group);
        Object resolution = (Object) configValue.invokeExact(resolutionSetting);
        Object quality = (Object) configValue.invokeExact(qualitySetting);
        return new DhLodProvider.HorizontalQuality((byte) configDetail.invokeExact(resolution),
                (int) configDistanceUnit.invokeExact(quality), (double) configQuadraticBase.invokeExact(quality));
    }
}
