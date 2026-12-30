package dev.minecraftue.bridge;

import java.util.Random;

/** Compare actual extracted request/near state against original scalar assignments. */
public final class LodPublicationHistoryContract {
    private record Settings(int id) {}
    private record Request(int id, int nearOption) {}
    private record Center(int x, int z) {}
    private static int assertions;
    private static void check(boolean ok, String message) {
        assertions++;
        if (!ok) throw new AssertionError(message);
    }

    public static void main(String[] args) {
        var actual = new LodPublicationHistory<Settings, Request, Center>();
        Settings reqSettings=null;
        int reqNear=0;
        Request reqCache=null, advertised=null;
        LodPublicationHistory.NearRange advertisedRange=null;
        Center advertisedCenter=null;
        long heartbeat=0;

        var rng = new Random(20261228L);
        var settings = new Settings[]{new Settings(1), new Settings(1), new Settings(2)};
        for (int i=0; i<20_000; ++i) {
            var setting=settings[rng.nextInt(settings.length)];
            int option=2+rng.nextInt(5);
            int expectedBuilds=reqSettings!=setting || reqNear!=option?1:0;
            int[] builds={0};
            Request newRequest=actual.request(setting,option,n->{builds[0]++; return new Request(setting.id(),n);});
            if (expectedBuilds!=0) {
                reqCache=new Request(setting.id(),option);
                reqSettings=setting;
                reqNear=option;
            }
            check(builds[0]==expectedBuilds && newRequest.equals(reqCache),"request identity/near cache");
            if (rng.nextInt(7)==0) {
                actual.resetAdvertised();
                advertised=null; advertisedRange=null;
            }
            boolean requestChanged=!newRequest.equals(advertised);
            check(actual.requestChanged(newRequest)==requestChanged,"request changed");
            boolean requestAccepted=rng.nextBoolean();
            // A rejected request stops before the near-state stage; no accepted cache mutation.
            if (requestChanged) {
                if (!requestAccepted) {
                    check(actual.requestChanged(newRequest),"rejected request pending");
                    continue;
                }
                actual.acceptedRequest(newRequest);
                advertised=newRequest;
            }
            var range=new LodPublicationHistory.NearRange(16+rng.nextInt(2),option,16,rng.nextInt(2));
            var center=new Center(rng.nextInt(3),rng.nextInt(3));
            long now=i*100_000_000L;
            boolean rangeChanged=!range.equals(advertisedRange);
            check(actual.rangeChanged(range)==rangeChanged,"range changed");
            boolean send=requestChanged || rangeChanged || !center.equals(advertisedCenter) || now>=heartbeat;
            check(actual.needsNearState(requestChanged,rangeChanged,center,now)==send,"near send condition");
            if (send && rng.nextBoolean()) {
                actual.acceptedNearState(range,center,now);
                advertisedRange=range; advertisedCenter=center; heartbeat=now+1_000_000_000L;
            }
            check(java.util.Objects.equals(actual.advertisedNearRange(),advertisedRange),"last accepted near state");
        }
        var s=new Settings(1); var r=new Request(1,4);
        var range=new LodPublicationHistory.NearRange(16,4,16,0);
        var pos=new Center(-8,9);
        actual.acceptedRequest(r);
        actual.acceptedNearState(range,pos,20);
        check(!actual.needsNearState(false,false,pos,1_000_000_019L),"heartbeat not early");
        check(actual.needsNearState(false,false,pos,1_000_000_020L),"heartbeat cutoff inclusive");
        actual.acceptedRequest(new Request(2,4));
        // This models accepted changed request and rejected otherwise identical near state.
        // Baseline does not force a new near send solely due to previous request change,
        // so next tick waits until center/range or heartbeat changes. Preserve, don't invent retry.
        check(!actual.requestChanged(new Request(2,4)) && !actual.rangeChanged(range)
                && !actual.needsNearState(false,false,pos,21),"baseline partial acceptance semantics");
        actual.resetAdvertised();
        check(actual.requestChanged(r) && actual.rangeChanged(range) && actual.advertisedNearRange()==null,"reset invalidates accepted facts");
        System.out.println("LodPublicationHistoryContract PASS: "+assertions+" assertions");
    }
}
