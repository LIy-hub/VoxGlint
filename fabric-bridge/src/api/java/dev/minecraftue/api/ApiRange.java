package dev.minecraftue.api;

/** Inclusive supported API versions. */
public record ApiRange(int min, int max) {
    public ApiRange {
        if (min < 1 || max < min) throw new IllegalArgumentException("Invalid API version range");
    }

    public static ApiRange exact(int version) { return of(version, version); }
    public static ApiRange of(int min, int max) { return new ApiRange(min, max); }
    public static ApiRange atLeast(int min) { return of(min, Integer.MAX_VALUE); }
    public boolean contains(int version) { return version >= min && version <= max; }
}
