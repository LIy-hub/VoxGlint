package dev.minecraftue.bridge.translator;

import dev.minecraftue.api.*;

import java.util.HashSet;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.function.BooleanSupplier;
import java.util.function.Supplier;

final class TranslatorChannelImpl implements Channel {
    private final Supplier<VoxGlintApi.Capabilities> capabilities;
    private final BooleanSupplier additiveLayers;
    private final Set<Model> models = new HashSet<>();
    private final Set<RigidRig> rigs = new HashSet<>();
    private final Set<DynamicTexture> textures = new HashSet<>();

    TranslatorChannelImpl(Supplier<VoxGlintApi.Capabilities> capabilities, BooleanSupplier additiveLayers) {
        this.capabilities = capabilities;
        this.additiveLayers = additiveLayers;
    }

    public VoxGlintApi.Capabilities capabilities() { return capabilities.get(); }
    public boolean supportsAdditiveLayers() { return additiveLayers.getAsBoolean(); }

    public synchronized Model createModel(Mesh mesh, Material material) {
        if (material.texture() instanceof Material.Dynamic dynamic) requireTexture(dynamic.texture());
        Model model = new Model(mesh, material);
        models.add(model);
        return model;
    }

    public synchronized Model createLayeredModel(Mesh mesh, Material base, Material.TextureSource additive) {
        if (base.texture() instanceof Material.Dynamic dynamic) requireTexture(dynamic.texture());
        if (additive instanceof Material.Dynamic dynamic) requireTexture(dynamic.texture());
        Model model = new Model(mesh, base, Objects.requireNonNull(additive));
        models.add(model);
        return model;
    }

    public synchronized RigidRig createRigidRig(Map<String, Model> parts) {
        parts.values().forEach(this::requireModel);
        RigidRig rig = new RigidRig(parts);
        rigs.add(rig);
        return rig;
    }

    public synchronized DynamicTexture createDynamicTexture(int width, int height) {
        DynamicTexture texture = new DynamicTexture(width, height);
        textures.add(texture);
        return texture;
    }

    public synchronized void release(Model model) { remove(models, model); }
    public synchronized void release(RigidRig rig) { remove(rigs, rig); }
    public synchronized void release(DynamicTexture texture) { remove(textures, texture); }

    private static <T> void remove(Set<T> handles, T handle) {
        if (!handles.remove(handle)) throw new IllegalArgumentException("Foreign or released handle");
    }

    synchronized void requireModel(Model model) {
        if (!models.contains(model)) throw new IllegalArgumentException("Foreign or released model");
        if (model.material().texture() instanceof Material.Dynamic dynamic) requireTexture(dynamic.texture());
        if (model.additive() instanceof Material.Dynamic dynamic) requireTexture(dynamic.texture());
    }

    synchronized void requireRig(RigidRig rig) {
        if (!rigs.contains(rig)) throw new IllegalArgumentException("Foreign or released rig");
    }

    private void requireTexture(DynamicTexture texture) {
        if (!textures.contains(texture)) throw new IllegalArgumentException("Foreign or released texture");
    }

    synchronized boolean owns(DynamicTexture texture) { return textures.contains(texture); }

    synchronized void clear() {
        models.clear();
        rigs.clear();
        textures.clear();
    }
}
