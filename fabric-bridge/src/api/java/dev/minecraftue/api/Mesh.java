package dev.minecraftue.api;

import java.util.ArrayList;
import java.util.List;

public record Mesh(Topology topology, List<Vertex> vertices) {
    public Mesh {
        vertices = List.copyOf(vertices);
        if (vertices.size() < 3 || vertices.size() > 8192 || vertices.size() % topology.size != 0) {
            throw new IllegalArgumentException("Invalid mesh vertex count");
        }
    }

    public enum Topology {
        TRIANGLES(3), QUADS(4);
        private final int size;
        Topology(int size) { this.size = size; }
        public int wireValue() { return size; }
    }

    public record Position(float x, float y, float z) {
        public Position {
            if (!(Math.abs(x) <= 128 && Math.abs(y) <= 128 && Math.abs(z) <= 128)) {
                throw new IllegalArgumentException("Vertex positions must be within ±128 blocks");
            }
        }
    }

    /** ARGB color, normalized face normal, and Minecraft block/sky light levels (0..15). */
    public record Vertex(Position position, float u, float v, int argb, float nx, float ny, float nz,
                         int blockLight, int skyLight) {
        public Vertex {
            java.util.Objects.requireNonNull(position);
            float norm = nx * nx + ny * ny + nz * nz;
            if (!(Math.abs(u) <= 1024 && Math.abs(v) <= 1024 && Math.abs(norm - 1) <= 0.005f
                    && blockLight >= 0 && blockLight <= 15 && skyLight >= 0 && skyLight <= 15)) {
                throw new IllegalArgumentException("Invalid UV, normal or light level");
            }
        }
    }

    public static final class Builder {
        private final Topology topology;
        private final List<Vertex> vertices = new ArrayList<>();

        public Builder(Topology topology) { this.topology = java.util.Objects.requireNonNull(topology); }

        public Builder vertex(Vertex vertex) {
            if (vertices.size() == 8192) throw new IllegalArgumentException("Mesh exceeds 8192 vertices");
            vertices.add(java.util.Objects.requireNonNull(vertex));
            return this;
        }

        public Builder quad(Position a, Position b, Position c, Position d, int argb, int blockLight, int skyLight) {
            double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
            double vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
            double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
            double length = Math.sqrt(nx * nx + ny * ny + nz * nz);
            if (!(length > 0)) throw new IllegalArgumentException("Degenerate quad");
            float x = (float) (nx / length), y = (float) (ny / length), z = (float) (nz / length);
            if (vertices.size() % topology.size != 0 || vertices.size() + (topology == Topology.QUADS ? 4 : 6) > 8192) {
                throw new IllegalArgumentException("Quad exceeds mesh capacity or splits a primitive");
            }
            Vertex va = new Vertex(a, 0, 0, argb, x, y, z, blockLight, skyLight);
            Vertex vb = new Vertex(b, 1, 0, argb, x, y, z, blockLight, skyLight);
            Vertex vc = new Vertex(c, 1, 1, argb, x, y, z, blockLight, skyLight);
            Vertex vd = new Vertex(d, 0, 1, argb, x, y, z, blockLight, skyLight);
            vertex(va).vertex(vb).vertex(vc);
            if (topology == Topology.TRIANGLES) vertex(va).vertex(vc);
            return vertex(vd);
        }

        public Builder box(float x0, float y0, float z0, float x1, float y1, float z1, int argb) {
            if (!(x0 < x1 && y0 < y1 && z0 < z1)) throw new IllegalArgumentException("Invalid box bounds");
            if (vertices.size() % topology.size != 0 || vertices.size() + (topology == Topology.QUADS ? 24 : 36) > 8192) {
                throw new IllegalArgumentException("Box exceeds mesh capacity or splits a primitive");
            }
            Position a = new Position(x0, y0, z0), b = new Position(x1, y0, z0);
            Position c = new Position(x1, y1, z0), d = new Position(x0, y1, z0);
            Position e = new Position(x0, y0, z1), f = new Position(x1, y0, z1);
            Position g = new Position(x1, y1, z1), h = new Position(x0, y1, z1);
            return quad(a, d, c, b, argb, 0, 15).quad(e, f, g, h, argb, 0, 15)
                    .quad(a, e, h, d, argb, 0, 15).quad(b, c, g, f, argb, 0, 15)
                    .quad(a, b, f, e, argb, 0, 15).quad(d, h, g, c, argb, 0, 15);
        }

        public Mesh build() { return new Mesh(topology, vertices); }
    }
}
