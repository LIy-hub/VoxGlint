package dev.minecraftue.api;

/** Resources are scoped to the entrypoint that creates them. */
public interface Channel {
    VoxGlintApi.Capabilities capabilities();
    Model createModel(Mesh mesh, Material material);

    /** Whether the current renderer accepts a second, unlit additive pass. Check during capture after reconnects. */
    default boolean supportsAdditiveLayers() { return false; }

    /**
     * Creates one reusable model with a base material and an additive texture using the same UVs, vertex colors
     * and pose. Each visible model consumes two instances and twice the mesh vertex count. The renderer must
     * support both passes at capture time. Existing v1 channel implementations may not offer this extension.
     */
    default Model createLayeredModel(Mesh mesh, Material base, Material.TextureSource additive) {
        throw new UnsupportedOperationException("This channel cannot create layered models");
    }
    RigidRig createRigidRig(java.util.Map<String, Model> parts);
    DynamicTexture createDynamicTexture(int width, int height);
    void release(Model model);
    void release(RigidRig rig);
    void release(DynamicTexture texture);
}
