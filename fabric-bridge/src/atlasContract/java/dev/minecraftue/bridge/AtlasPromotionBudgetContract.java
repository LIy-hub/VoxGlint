package dev.minecraftue.bridge;

import java.util.List;
import java.util.Set;

final class AtlasPromotionBudgetContract {
    private static void check(boolean result,String reason) { if(!result) throw new AssertionError(reason); }
    public static void main(String[] args) {
        var source=List.of(new AtlasPromotionBudget.Sprite("z",16,16,true,1),
                new AtlasPromotionBudget.Sprite("a",16,16,true,2),
                new AtlasPromotionBudget.Sprite("x",128,128,false,0),
                new AtlasPromotionBudget.Sprite("b",16,16,true,2));
        AtlasPromotionBudget.Probe capacity = sprites -> {
            check(sprites.get(2).width()==128,"pack-provided high-res tile unchanged");
            long count=sprites.stream().filter(s->s.width()==64).count();
            if(count>2) return null;
            return new AtlasPromotionBudget.Fit(256,256,5);
        };
        var plan=AtlasPromotionBudget.plan(source,256,AtlasPromotionBudget.DEFAULT_GPU_BYTES,capacity);
        check(plan.promoted().equals(Set.of("a","b")),"priority then deterministic name");
        check(plan.trials()<=AtlasPromotionBudget.MAX_TRIALS,"bounded probe work");
        check(AtlasPromotionBudget.plan(source,256,0,capacity).promoted().isEmpty(),"zero disables");
        check(AtlasPromotionBudget.plan(source,128,Long.MAX_VALUE,capacity).promoted().isEmpty(),"actual edge cap");
        check(AtlasPromotionBudget.plan(source,256,Long.MAX_VALUE,s->null).promoted().isEmpty(),"base rejection");
        try {
            AtlasPromotionBudget.plan(source,256,Long.MAX_VALUE,s->{throw new IllegalStateException("unknown probe");});
            throw new AssertionError("unexpected probe failure accepted");
        } catch(IllegalStateException expected) {}
        check(new AtlasPromotionBudget.Fit(1024,2048,5).threePlaneBytes()==33521664L,"mip bytes");
        check(AtlasPromotionBudget.configuredBudget("0")==0,"zero setting");
        check(AtlasPromotionBudget.configuredBudget("bad")==AtlasPromotionBudget.DEFAULT_GPU_BYTES,"invalid setting fallback");
        check(AtlasPromotionBudget.configuredBudget("-1")==AtlasPromotionBudget.DEFAULT_GPU_BYTES,"negative setting fallback");
        System.out.println("Atlas promotion budget contract passed");
    }
}
