package dev.minecraftue.bridge.mixin;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import dev.minecraftue.bridge.ParticleLighting;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.particle.FlameParticle;
import net.minecraft.client.particle.LavaParticle;
import net.minecraft.client.particle.Particle;
import net.minecraft.client.particle.SingleQuadParticle;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(SingleQuadParticle.class)
abstract class ParticleLightingMixin extends Particle {
    private ParticleLightingMixin(ClientLevel level, double x, double y, double z) {
        super(level, x, y, z);
    }

    // Compare the particle's own override with vanilla light at its exact position.
    // A bright sky or a nearby torch alone must never make dust emissive.
    @ModifyExpressionValue(method = "extractRotatedQuad(Lnet/minecraft/client/renderer/state/level/QuadParticleRenderState;Lorg/joml/Quaternionf;FFFF)V", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/particle/SingleQuadParticle;getLightCoords(F)I"))
    private int bridge$particleLight(int light) {
        if (!ParticleLighting.capturing()) return light;
        boolean fire = (Object) this instanceof FlameParticle || (Object) this instanceof LavaParticle;
        int tagged = !fire && (light & 255) == 0 ? light
                : ParticleLighting.tag(light, fire ? 0 : super.getLightCoords(0.0f), fire);
        return ParticleLighting.tagWater(tagged, getClass());
    }
}
