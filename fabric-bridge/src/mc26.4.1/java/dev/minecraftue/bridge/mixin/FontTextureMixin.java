package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.font.GlyphBitmap;
import com.mojang.blaze3d.font.GlyphInfo;
import dev.minecraftue.bridge.TextureOrigin;
import net.minecraft.client.renderer.texture.TextureResources;
import net.minecraft.client.gui.font.FontTexture;
import net.minecraft.client.gui.font.glyphs.BakedSheetGlyph;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(FontTexture.class)
abstract class FontTextureMixin {
    @Shadow @Final private TextureResources texture;

    @Inject(method = "add", at = @At("RETURN"))
    private void minecraftUe$glyphAdded(GlyphInfo info, GlyphBitmap bitmap, CallbackInfoReturnable<BakedSheetGlyph> cir) {
        if (cir.getReturnValue() != null) {
            ((TextureOrigin) (Object) texture).minecraftUe$uploaded();
        }
    }
}
