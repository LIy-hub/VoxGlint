package dev.minecraftue.api;

import java.util.Objects;

/** Immutable geometry and material handle. Create through the owning channel. */
public final class Model {
    private final Mesh mesh;
    private final Material material;
    private final Material.TextureSource additive;

    public Model(Mesh mesh, Material material) {
        this(mesh, material, null);
    }

    public Model(Mesh mesh, Material material, Material.TextureSource additive) {
        this.mesh = Objects.requireNonNull(mesh);
        this.material = Objects.requireNonNull(material);
        this.additive = additive;
        if (additive != null && material.blendMode() == Material.BlendMode.TRANSLUCENT && material.sortLayer() == 3) {
            throw new IllegalArgumentException("A translucent base needs a higher sort layer for the additive pass");
        }
    }

    public Mesh mesh() { return mesh; }
    public Material material() { return material; }
    /** Additional unlit pass, or null for a single material. */
    public Material.TextureSource additive() { return additive; }
}
