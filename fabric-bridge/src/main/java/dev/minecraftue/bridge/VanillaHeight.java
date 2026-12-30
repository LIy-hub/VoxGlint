package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.logging.LogUtils;
import net.minecraft.server.packs.resources.ResourceManager;
import org.slf4j.Logger;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/** Optional built-in height resource. Conservative matching avoids applying a
 * built-in displacement profile when an external pack supplies sidecars. */
final class VanillaHeight {
    static final String PATH = "/assets/minecraft_ue_bridge/vanilla.height";
    private static final Logger LOGGER=LogUtils.getLogger();
    private static final HeightContainer.Library LIBRARY=load();
    private VanillaHeight() {}

    private static HeightContainer.Library load() {
        try(var input=VanillaHeight.class.getResourceAsStream(PATH)) {
            if(input==null) return HeightContainer.Library.empty();
            return HeightContainer.read(input);
        } catch(IOException | RuntimeException failure) {
            LOGGER.warn("Ignoring optional VoxGlint height library: {}", failure.toString());
            return HeightContainer.Library.empty();
        }
    }

    static HeightContainer.Entry match(TerrainAtlas.Sprite sprite, ResourceManager resources) {
        if (!sprite.name().getNamespace().equals("minecraft")) return null;
        String name=sprite.name().getPath();
        if (!name.startsWith("block/")) return null;
        var entry=LIBRARY.entry(name.substring(6));
        if(entry==null || !entry.varied() || resources==null || sprite.width()!=sprite.height()
                || (sprite.width()!=16 && sprite.width()!=64)
                || sprite.frames().length!=1 || sprite.frames()[0]!=0
                || sprite.frameX()!=0 || sprite.frameY()!=0
                || sprite.images().length==0 || sprite.images()[0]==null)
            return null;
        // Conservatively skip any explicit external _n/_s resource, including
        // a malformed one: no mix of built-in relief with foreign normal maps.
        for(String suffix: new String[]{"_n","_s"}) {
            if(resources.getResource(TerrainMaterialAtlas.sidecarPath(sprite.name(),suffix)).isPresent())
                return null;
        }
        // An explicit animation declaration is disqualifying even if only one
        // frame appears in the prepared sprite list.
        if(resources.getResource(sprite.name().withPrefix("textures/").withSuffix(".png.mcmeta")).isPresent())
            return null;
        NativeImage img=sprite.images()[0];
        int edge=sprite.width();
        if(img.getWidth()!=edge || img.getHeight()!=edge) return null;
        int scale=edge/16;
        byte[] rgba=new byte[16*16*4];
        for(int y=0,k=0;y<16;y++) for(int x=0;x<16;x++,k+=4) {
            int c=McAtlas.pixel(img,x*scale,y*scale);
            if((c>>>24)!=255) return null;
            for(int v=0;v<scale;v++) for(int u=0;u<scale;u++)
                if(McAtlas.pixel(img,x*scale+u,y*scale+v)!=c) return null;
            rgba[k]=(byte)(c>>>16); rgba[k+1]=(byte)(c>>>8);
            rgba[k+2]=(byte)c; rgba[k+3]=(byte)(c>>>24);
        }
        return entry.matches(rgba)?entry:null;
    }

    static TerrainHeightPlane prepare(TerrainAtlasCache.Layout layout, List<TerrainAtlas.Sprite> sprites,
                                      ResourceManager resources) {
        var matched=new ArrayList<TerrainHeightPlane.Sprite>();
        for(var sprite:sprites) {
            var entry=match(sprite,resources);
            if(entry!=null) matched.add(new TerrainHeightPlane.Sprite(sprite.x(),sprite.y(),
                    sprite.width(),sprite.padding(),entry));
        }
        LOGGER.info("POM height matched {} sprites, {}x{} {} mips", matched.size(), layout.width(), layout.height(), layout.mips());
        return new TerrainHeightPlane(layout.width(),layout.height(),layout.mips(),layout.scaleShift(),
                matched,LIBRARY.revision());
    }
}
