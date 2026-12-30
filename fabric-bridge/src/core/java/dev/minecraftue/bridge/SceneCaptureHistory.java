package dev.minecraftue.bridge;

/** Client-thread capture basis and coalesced environment advertisement facts. */
final class SceneCaptureHistory<Models, Atlas, Environment> {
    record MeshOptions(boolean ambientOcclusion, boolean cutoutLeaves, int biomeBlendRadius,
                       boolean connectedGlass, boolean cullInnerLeaves) {}

    private Models modelSource;
    private Atlas atlasSource;
    private MeshOptions meshOptions;
    private boolean sampleEnvironment;
    private Environment advertisedEnvironment;
    private boolean advertisedExtended;

    boolean basisChanged(Models models, Atlas atlas, MeshOptions options) {
        return modelSource != models || atlasSource != atlas || !options.equals(meshOptions);
    }

    void selectBasis(Models models, Atlas atlas, MeshOptions options) {
        modelSource = models;
        atlasSource = atlas;
        meshOptions = options;
    }

    Models modelSource() { return modelSource; }

    void resetEnvironment() {
        sampleEnvironment = false;
        advertisedEnvironment = null;
        advertisedExtended = false;
    }

    void requestEnvironmentSample() { sampleEnvironment = true; }
    boolean environmentSamplePending() { return sampleEnvironment; }
    void consumeEnvironmentSample() { sampleEnvironment = false; }

    boolean environmentChanged(Environment environment, boolean extended) {
        return !environment.equals(advertisedEnvironment) || extended != advertisedExtended;
    }

    // The existing environment channel coalesces (void send), not a reliable
    // terrain acknowledgement. Preserve the old cache-after-send semantics.
    void environmentSent(Environment environment, boolean extended) {
        advertisedEnvironment = environment;
        advertisedExtended = extended;
    }
}
