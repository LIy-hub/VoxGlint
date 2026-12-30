package dev.minecraftue.bridge;

import java.util.Map;

import static dev.minecraftue.bridge.BridgeGraphicsSettings.Setting;

/** UI policy for the output that UE reports, independent of the player's requested mode. */
final class HdrDisplay {
    static final int DEFAULT_WHITE_NITS = 203;
    static final int CALIBRATION_SECONDS = 12;

    private HdrDisplay() {}

    static boolean active(Map<String, String> status) {
        String format = status.get("HdrFormat");
        return "Active".equals(status.get("HdrReason"))
                && ("scRGB".equals(format) || "HDR10".equals(format));
    }

    static boolean calibrationEnded(Map<String, String> status, boolean seen) {
        // Dragging a slider can briefly renegotiate HDR. A transient report must
        // not close the controls or send a cancellation while the mouse is down.
        if (status.isEmpty() || "Switching".equals(status.get("HdrReason"))) return false;
        return !active(status) || (seen && "0".equals(status.get(Setting.HDR_CALIBRATION_REQUEST.effectiveKey)));
    }

    static String report(Map<String, String> status, boolean zh) {
        if (status.isEmpty()) return zh ? "等待连接渲染器" : "Waiting for renderer";
        if (active(status)) return status.get("HdrFormat");
        return switch (status.getOrDefault("HdrReason", "")) {
            case "Off" -> "SDR";
            case "NoDisplay" -> zh ? "SDR · 未找到当前显示器" : "SDR · Display not found";
            case "NoHDR" -> zh ? "SDR · 检查系统和显示器的 HDR 状态" : "SDR · Check display and system HDR";
            case "NoPeak" -> zh ? "SDR · 屏幕未报告峰值，请手动设置峰值" : "SDR · No display peak reported. Set peak manually.";
            case "Unsupported" -> zh ? "SDR · 当前渲染环境不支持 HDR" : "SDR · HDR unavailable on this platform";
            case "Disabled" -> zh ? "SDR · 渲染器已禁用 HDR" : "SDR · HDR disabled by renderer";
            case "Failed" -> zh ? "SDR · HDR 输出切换失败" : "SDR · HDR switch failed";
            case "Switching" -> zh ? "正在切换输出" : "Switching output";
            default -> zh ? "未收到 HDR 输出状态" : "No HDR status reported";
        };
    }

    // Give 200–1000 nit displays most of the track. Keep exact file values until the player edits them.
    static double peakFraction(int nits) {
        if (nits == 0) return 0;
        if (nits <= 1000) return 0.05 + 0.60 * (nits - 200) / 800;
        if (nits <= 2000) return 0.65 + 0.20 * (nits - 1000) / 1000;
        return 0.85 + 0.15 * (nits - 2000) / 8000;
    }

    static int peakNits(double fraction) {
        if (fraction < 0.025) return 0;
        if (fraction <= 0.65) return 200 + 10 * (int) Math.round(Math.max(0, fraction - 0.05) * 80 / 0.60);
        if (fraction <= 0.85) return 1000 + 25 * (int) Math.round((fraction - 0.65) * 40 / 0.20);
        return 2000 + 200 * (int) Math.round((fraction - 0.85) * 40 / 0.15);
    }

    static int stepPeak(int current, int direction) {
        if (current == 0) return direction > 0 ? 200 : 0;
        if (current == 200 && direction < 0) return 0;
        return BridgeMath.clamp(current + direction * 10, 200, Setting.HDR_PEAK_NITS.max);
    }

    // Odd requests start the chart, even ones dismiss it. Repeated starts after timeout
    // must still change the request ID. A late dismissal must never reopen the chart.
    static int nextRequest(int previous, boolean show) {
        int next = previous + 1;
        if (((next & 1) != 0) != show) next++;
        return next <= Setting.HDR_CALIBRATION_REQUEST.max ? next : show ? 1 : 2;
    }
}
