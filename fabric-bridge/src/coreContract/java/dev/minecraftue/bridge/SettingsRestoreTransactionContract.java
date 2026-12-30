package dev.minecraftue.bridge;

import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

public final class SettingsRestoreTransactionContract {
    private static int assertions;
    private static void check(boolean ok,String message) {
        assertions++;
        if(!ok) throw new AssertionError(message);
    }
    private static SettingsRestoreTransaction.IoAction action(List<String> trace,String label,IOException failure) {
        return () -> { trace.add(label); if(failure!=null) throw failure; };
    }

    public static void main(String[] args) throws IOException {
        var trace=new ArrayList<String>();
        // Independently enumerate all save and compensation failure combinations.
        for(int mask=0;mask<128;mask++) {
            final boolean bridgeChanged=(mask&1)!=0, hasQuality=(mask&2)!=0;
            IOException gfx=(mask&4)!=0?new IOException("gfx"):null;
            IOException bridge=(mask&8)!=0?new IOException("bridge"):null;
            IOException quality=(mask&16)!=0?new IOException("quality"):null;
            IOException restoreBridge=(mask&32)!=0?new IOException("restoreBridge"):null;
            IOException restoreGraphics=(mask&64)!=0?new IOException("restoreGraphics"):null;
            trace.clear();
            IOException caught=null;
            try {
                SettingsRestoreTransaction.save(action(trace,"graphics",gfx),() -> {trace.add("bridge-check");return bridgeChanged;},
                        action(trace,"bridge",bridge),action(trace,"restore-bridge",restoreBridge),hasQuality,
                        action(trace,"quality",quality),action(trace,"restore-graphics",restoreGraphics));
            } catch(IOException failure) { caught=failure; }

            List<String> expected=new ArrayList<>(); List<Throwable> suppressed=new ArrayList<>();
            IOException expectedFailure=null;
            expected.add("graphics");
            if(gfx!=null) expectedFailure=gfx;
            else {
                expected.add("bridge-check");
                if(bridgeChanged) {
                    expected.add("bridge");
                    if(bridge!=null) expectedFailure=bridge;
                }
                if(expectedFailure==null && hasQuality) {
                    expected.add("quality");
                    if(quality!=null) expectedFailure=quality;
                }
                if(expectedFailure!=null) {
                    if(bridgeChanged && bridge==null) {
                        expected.add("restore-bridge");
                        if(restoreBridge!=null) suppressed.add(restoreBridge);
                    }
                    expected.add("restore-graphics");
                    if(restoreGraphics!=null) suppressed.add(restoreGraphics);
                }
            }
            check(trace.equals(expected),"original ordered writes/compensations: "+mask);
            check(caught==expectedFailure,"original failure identity: "+mask);
            check(caught==null || List.of(caught.getSuppressed()).equals(suppressed),"suppressed failures and order: "+mask);
        }
        for (int mask = 0; mask < 8; mask++) {
            trace.clear();
            var failure = new IOException("far");
            var expected = new ArrayList<Throwable>();
            var actions = new SettingsRestoreTransaction.IoAction[3];
            var labels = List.of("quality", "bridge", "graphics");
            for (int i = 0; i < actions.length; i++) {
                IOException error = (mask & (1 << i)) != 0 ? new IOException(labels.get(i)) : null;
                actions[i] = action(trace, labels.get(i), error);
                if (error != null) expected.add(error);
            }
            var reported = SettingsRestoreTransaction.compensate(failure, actions);
            check(reported == failure, "far terrain I/O failure retained");
            check(trace.equals(labels), "all committed writes compensated in reverse order");
            check(List.of(reported.getSuppressed()).equals(expected), "all rollback failures retained");
        }
        trace.clear();
        // Runtime exceptions are not transformed into IOException/rollback: baseline behavior.
        var runtime=new IllegalStateException("unexpected");
        try {
            SettingsRestoreTransaction.save(action(trace,"graphics",null),()->true,
                    ()->{throw runtime;},action(trace,"restore-bridge",null),true,
                    action(trace,"quality",null),action(trace,"restore-graphics",null));
            throw new AssertionError("expected runtime exception");
        }catch(IllegalStateException actual){check(actual==runtime && trace.equals(List.of("graphics")),"runtime exception semantics");}
        System.out.println("SettingsRestoreTransactionContract PASS: "+assertions+" assertions");
    }
}
