package dev.minecraftue.bridge;

import com.sun.jna.Memory;
import com.sun.jna.Native;
import com.sun.jna.Pointer;
import com.sun.jna.Structure;
import com.sun.jna.WString;
import com.sun.jna.win32.StdCallLibrary;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;

/** 26.3 no longer includes TinyFD and forces AWT headless. Called on the installer worker. */
final class Win32ZipPicker {
    private Win32ZipPicker() {}
    private static final int OFN_NOCHANGEDIR = 0x8, OFN_PATHMUSTEXIST = 0x800, OFN_FILEMUSTEXIST = 0x1000;
    private static final int OFN_EXPLORER = 0x80000, OFN_DONTADDTORECENT = 0x2000000;
    private static final int MAX_PATH_CHARS = 32768;

    private interface Dialogs extends StdCallLibrary {
        Dialogs INSTANCE = Native.load("comdlg32", Dialogs.class);
        boolean GetOpenFileNameW(OpenFileName data);
        int CommDlgExtendedError();
    }

    @Structure.FieldOrder({"size", "owner", "instance", "filter", "customFilter", "maxCustomFilter",
            "filterIndex", "file", "maxFile", "fileTitle", "maxFileTitle", "initialDir", "title", "flags",
            "fileOffset", "fileExtension", "defaultExtension", "customData", "hook", "templateName",
            "reserved", "reservedSize", "flagsEx"})
    public static final class OpenFileName extends Structure {
        public int size;
        public Pointer owner, instance, filter, customFilter;
        public int maxCustomFilter, filterIndex;
        public Pointer file;
        public int maxFile;
        public Pointer fileTitle;
        public int maxFileTitle;
        public Pointer initialDir;
        public WString title;
        public int flags;
        public short fileOffset, fileExtension;
        public Pointer defaultExtension, customData, hook, templateName, reserved;
        public int reservedSize, flagsEx;
    }

    static Path select(String title) throws IOException {
        byte[] zip = "VoxGlint renderer ZIP\0*.zip\0\0".getBytes(StandardCharsets.UTF_16LE);
        try (var filter = new Memory(zip.length); var buffer = new Memory(MAX_PATH_CHARS * Native.WCHAR_SIZE)) {
            filter.write(0, zip, 0, zip.length);
            buffer.clear();
            var request = new OpenFileName();
            request.size = request.size();
            request.title = new WString(title);
            request.file = buffer;
            request.maxFile = MAX_PATH_CHARS;
            request.filter = filter;
            request.filterIndex = 1;
            request.flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT;
            if (Dialogs.INSTANCE.GetOpenFileNameW(request)) return Path.of(buffer.getWideString(0));
            int error = Dialogs.INSTANCE.CommDlgExtendedError();
            if (error != 0) throw new IOException("GetOpenFileNameW failed: 0x" + Integer.toHexString(error));
            return null; // Cancelled by the user.
        }
    }
}
