package dev.minecraftue.bridge;

import java.util.Random;
import java.util.function.LongSupplier;

/** Portable differential test of the extracted production control history. */
public final class ControlHistoryContract {
    private static int assertions;
    private static void check(boolean ok, String message) {
        assertions++;
        if (!ok) throw new AssertionError(message);
    }
    private static boolean same(float a, float b) {
        return Float.floatToRawIntBits(a) == Float.floatToRawIntBits(b);
    }
    private static boolean same(double a, double b) {
        return Double.doubleToRawLongBits(a) == Double.doubleToRawLongBits(b);
    }

    public static void main(String[] args) {
        var actual = new ControlHistory();
        long tickId=0, tickNs=0, epoch=0;
        int teleport=0;
        boolean lastLook=false, eyeHeight=false, eyePose=false, force=false;
        float prev=0, curr=0, fov=70f, aspect=16f/9f, main=1f, off=1f;
        double x=0,y=0,z=0;
        var random = new Random(20261228L);
        for (int step=1; step<=30_000; ++step) {
            boolean a=random.nextBoolean(), b=random.nextBoolean(), c=random.nextBoolean();
            float v=random.nextFloat()*6f-3f, v2=random.nextFloat()*3f;
            final long now=step*123_456_789L;
            switch (random.nextInt(9)) {
                case 0 -> {
                    final boolean shouldAdvance=a && b && !c;
                    actual.advanceTick(a,b,c, () -> {
                        check(shouldAdvance, "clock sampled only at original checkpoint");
                        return now;
                    });
                    if (a && b && !c) {tickId++; tickNs=now;}
                }
                case 1 -> {
                    actual.updateGameplayLook(a,b);
                    if (b || (a && !lastLook)) epoch++;
                    lastLook=a;
                }
                case 2 -> {
                    actual.updateEyeHeight(v,a,b);
                    if (!eyeHeight) {prev=curr=v; eyeHeight=true;}
                    else if (a && !b) {prev=curr; curr+=(v-curr)*0.5f;}
                }
                case 3 -> {
                    actual.resetView();
                    eyeHeight=eyePose=lastLook=force=false;
                }
                case 4 -> {actual.bumpOverride(); epoch++;}
                case 5 -> {actual.noteTeleport(); teleport++;}
                case 6 -> {actual.clearEyeHeight(); eyeHeight=false;}
                case 7 -> {actual.forceAuthoritativeLook(a); force=a;}
                case 8 -> {
                    x=random.nextDouble(); y=-random.nextDouble(); z=random.nextDouble();
                    actual.captureEyePose(x,y,z,v,v2); eyePose=true; fov=v; aspect=v2;
                    actual.updateHandEquip(v,v2); main=v; off=v2;
                }
            }
            check(actual.tickCounter()==tickId && actual.lastTickTimeNs()==tickNs, "tick and timestamp");
            check(actual.overrideEpoch()==epoch && actual.teleportEpoch()==teleport, "override and teleport");
            check(actual.hasEyeHeight()==eyeHeight && same(actual.prevEyeHeight(),prev) && same(actual.currEyeHeight(),curr), "eye height flags and exact float");
            check(actual.hasEyePose()==eyePose && same(actual.lastEyeX(),x) && same(actual.lastEyeY(),y) && same(actual.lastEyeZ(),z), "eye pose flags and exact coordinates");
            check(same(actual.lastVerticalFov(),fov) && same(actual.lastAspectRatio(),aspect), "projection history");
            check(same(actual.mainHandEquip(),main) && same(actual.offHandEquip(),off), "hand equip");
            check(actual.isAuthoritativeLookForced()==force, "authoritative look gate");
        }
        // Explicit control transition: look entering gameplay is exactly one override; reset does not reset counters.
        long before=actual.overrideEpoch();
        actual.resetView();
        actual.updateGameplayLook(true,false);
        check(actual.overrideEpoch()==before+1,"gameplay entry bump");
        actual.updateGameplayLook(true,false);
        check(actual.overrideEpoch()==before+1,"no duplicate bump");
        actual.updateGameplayLook(true,true);
        check(actual.overrideEpoch()==before+2,"explicit override bump");
        long expected=actual.overrideEpoch();
        for (int mask=0; mask<64; ++mask) {
            boolean active=(mask&1)!=0;
            int scene=(mask&2)!=0?12:11, capture=(mask&4)!=0?8:7;
            long ack=(mask&8)!=0?expected:expected-1;
            float yaw=(mask&16)!=0?15f:Float.NaN, pitch=(mask&32)!=0?-99f:Float.POSITIVE_INFINITY;
            check(actual.acceptsLook(active,scene,12,capture,8,ack,yaw,pitch)==(mask==63),
                    "look rejects stale scene, capture, epoch or nonfinite values");
        }
        System.out.println("ControlHistoryContract PASS: " + assertions + " assertions");
    }
}
