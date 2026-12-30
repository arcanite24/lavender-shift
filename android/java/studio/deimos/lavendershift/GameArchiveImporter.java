package studio.deimos.lavendershift;

import java.io.EOFException;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.Deque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Pure-Java retail archive importer for Android standalone setup.
 *
 * Supports Forza Horizon 2 (Title ID 4D530AA4):
 *  - Xbox 360 XDVDFS disc images (.iso: XISO, XGD3, XGD2, XGD1) for the USA
 *    disc (media 7C7779D1), read directly from a seekable FileChannel without
 *    creating a temporary copy.
 *  - Xbox 360 STFS Title Update v2 containers (media 54FD9324, e.g.
 *    tu00000001_00000000), unpacking the full directory tree including
 *    Audio/VO/ voiceover assets and media.zip.
 *  - Title Update v2 .zip archives containing either the STFS package (at root
 *    or inside a subfolder such as 4D530AA4/000B0000/) or the extracted TU2
 *    files directly.
 *
 * Verifies the USA disc executables and TU2 .xexp patches against the pinned
 * SHA-256 hashes from tools/lavender_setup.py and tools/verify-extracted-game.ps1.
 */
final class GameArchiveImporter {
    static final int FH2_TITLE_ID = 0x4D530AA4;
    static final int FH2_DISC_MEDIA_ID = 0x7C7779D1;
    static final int FH2_UPDATE_MEDIA_ID = 0x54FD9324;

    static final String TU2_PACKAGE_NAME = "tu00000001_00000000";
    static final String TU2_PACKAGE_SHA256 =
            "DD30EB1C380D5F66C5FAFED6AB05D8708640C641D78B1665D2E6F056F54C6FF5";

    static final String[] TU2_REQUIRED_FILES = {
            "default.xexp",
            "SpeechFacade_default.xexp",
            "XMediaFacade_default.xexp"
    };

    private static final byte[] XDVDFS_MAGIC =
            "MICROSOFT*XBOX*MEDIA".getBytes(StandardCharsets.US_ASCII);
    private static final long[] XDVDFS_PARTITION_OFFSETS = {
            0L, 0x2080000L, 0xFD90000L, 0x18300000L
    };
    private static final int XDVDFS_SECTOR_SIZE = 2048;
    private static final long MAX_DIR_TABLE_BYTES = 64L << 20;

    private static final int STFS_BLOCK_SIZE = 0x1000;
    private static final int STFS_L0_BLOCKS = 170;
    private static final int STFS_L1_BLOCKS = 170 * 170;
    private static final int STFS_END_OF_CHAIN = 0xFFFFFF;
    private static final int STFS_MAGIC_CON = 0x434F4E20;
    private static final int STFS_MAGIC_PIRS = 0x50495253;
    private static final int STFS_MAGIC_LIVE = 0x4C495645;

    private static final Map<String, ExpectedFile> BASE_EXECUTABLES;
    private static final Map<String, ExpectedFile> TU2_REQUIRED_PATCHES;
    private static final ExpectedFile TU2_MEDIA_ZIP = new ExpectedFile(
            "media.zip", 3389718L,
            "5DD17F689FFE6F4FFB74092C453ED0613ADD60F7B852EC9B6EAE0F92530382BB");

    static {
        Map<String, ExpectedFile> base = new LinkedHashMap<>();
        putExpected(base, "default.xex", 21807104L,
                "516B04D7C69313CC581062E44030AF3636F689E7F09EED1A709E4319F031FEB7");
        putExpected(base, "XMediaFacade_default.xex", 2662400L,
                "1B0801641622F04390ECE6CDC0E2D1C0AF3AEE47CAD59EC5C4999A3A3EA56490");
        putExpected(base, "SpeechFacade_default.xex", 2203648L,
                "275ED7039B08F3D9BFB0FB690B641DC9D97323E73BCF7A4618C84C0306227878");
        BASE_EXECUTABLES = Collections.unmodifiableMap(base);

        Map<String, ExpectedFile> tu2 = new LinkedHashMap<>();
        putExpected(tu2, "default.xexp", 2131968L,
                "7D7DD5DE3142CA10A1F20F202C4275CA3BD763117A59B7A6A65F364BF52296C9");
        putExpected(tu2, "SpeechFacade_default.xexp", 411648L,
                "E524C76E947F34A822BB785FBF791A137C307DD0B34EF7CDE9E291F66F336B5F");
        putExpected(tu2, "XMediaFacade_default.xexp", 411648L,
                "E629891D5697AEF11761225AC8C4BD51F41947E62DFABF9B405473623250BC1F");
        TU2_REQUIRED_PATCHES = Collections.unmodifiableMap(tu2);
    }

    private static void putExpected(Map<String, ExpectedFile> map, String name, long size, String sha256) {
        map.put(name.toLowerCase(Locale.ROOT), new ExpectedFile(name, size, sha256));
    }

    interface ProgressListener {
        void onStatus(String message);
        void onProgress(long doneBytes, long totalBytes, int fileNumber, int fileCount);
    }

    private static final class ExpectedFile {
        final String canonicalName;
        final long size;
        final String sha256;

        ExpectedFile(String canonicalName, long size, String sha256) {
            this.canonicalName = canonicalName;
            this.size = size;
            this.sha256 = sha256;
        }
    }

    private static final class IsoEntry {
        final String guestPath;
        final long sector;
        final long size;

        IsoEntry(String guestPath, long sector, long size) {
            this.guestPath = guestPath;
            this.sector = sector;
            this.size = size;
        }
    }

    private static final class DirTask {
        final String prefix;
        final long sector;
        final long size;

        DirTask(String prefix, long sector, long size) {
            this.prefix = prefix;
            this.sector = sector;
            this.size = size;
        }
    }

    private GameArchiveImporter() {}

    // ---- Format detection -----------------------------------------------

    static boolean isXdvdfsIso(FileChannel channel) {
        try {
            return findXdvdfsHeader(channel) != null;
        } catch (IOException error) {
            return false;
        }
    }

    static boolean isStfsMagic(byte[] header4) {
        if (header4 == null || header4.length < 4) return false;
        int magic = u32BE(header4, 0);
        return magic == STFS_MAGIC_LIVE || magic == STFS_MAGIC_PIRS || magic == STFS_MAGIC_CON;
    }

    static boolean isZipMagic(byte[] header4) {
        if (header4 == null || header4.length < 4) return false;
        return header4[0] == 0x50 && header4[1] == 0x4B
                && (header4[2] == 0x03 || header4[2] == 0x05 || header4[2] == 0x07)
                && (header4[3] == 0x04 || header4[3] == 0x06 || header4[3] == 0x08);
    }

    static boolean zipLooksLikeTitleUpdate(InputStream in) {
        try (ZipInputStream zis = new ZipInputStream(in)) {
            boolean hasDefault = false;
            boolean hasSpeech = false;
            boolean hasXMedia = false;
            byte[] head = new byte[4];
            ZipEntry entry;
            while ((entry = zis.getNextEntry()) != null) {
                if (entry.isDirectory()) continue;
                String base = baseName(entry.getName());
                if (base == null) continue;
                if (base.equalsIgnoreCase(TU2_PACKAGE_NAME)) {
                    return true;
                }
                if (base.equalsIgnoreCase("default.xexp")) hasDefault = true;
                if (base.equalsIgnoreCase("SpeechFacade_default.xexp")) hasSpeech = true;
                if (base.equalsIgnoreCase("XMediaFacade_default.xexp")) hasXMedia = true;
                if (hasDefault && hasSpeech && hasXMedia) return true;
                if (readUpTo(zis, head, 4) == 4 && isStfsMagic(head)) {
                    return true;
                }
            }
            return false;
        } catch (IOException error) {
            return false;
        }
    }

    // ---- Xbox 360 ISO (XDVDFS) extraction -------------------------------

    private static final class XdvdfsHeader {
        final long partitionOffset;
        final long rootSector;
        final long rootSize;

        XdvdfsHeader(long partitionOffset, long rootSector, long rootSize) {
            this.partitionOffset = partitionOffset;
            this.rootSector = rootSector;
            this.rootSize = rootSize;
        }
    }

    private static XdvdfsHeader findXdvdfsHeader(FileChannel channel) throws IOException {
        long fileSize = channel.size();
        byte[] header = new byte[28];
        for (long offset : XDVDFS_PARTITION_OFFSETS) {
            long pos = offset + 32L * XDVDFS_SECTOR_SIZE;
            if (pos + header.length > fileSize) continue;
            readFully(channel, pos, header, 0, header.length);
            if (startsWith(header, XDVDFS_MAGIC)) {
                long rootSector = u32LE(header, 20);
                long rootSize = u32LE(header, 24);
                return new XdvdfsHeader(offset, rootSector, rootSize);
            }
        }
        return null;
    }

    static int extractIso(FileChannel channel, File gameDiscDir, File incompleteMarker,
                          ProgressListener listener) throws IOException {
        if (listener != null) listener.onStatus("Reading Xbox 360 disc image…");
        XdvdfsHeader header = findXdvdfsHeader(channel);
        if (header == null) {
            throw new IOException("not an Xbox 360 disc image (XDVDFS header not found)");
        }

        List<IsoEntry> entries = listXdvdfsFiles(channel, header);
        Map<String, IsoEntry> byLower = new HashMap<>();
        for (IsoEntry entry : entries) {
            byLower.put(entry.guestPath.toLowerCase(Locale.ROOT), entry);
        }
        for (ExpectedFile exe : BASE_EXECUTABLES.values()) {
            IsoEntry found = byLower.get(exe.canonicalName.toLowerCase(Locale.ROOT));
            if (found == null) {
                throw new IOException("unsupported disc image: missing " + exe.canonicalName);
            }
            if (found.size != exe.size) {
                throw new IOException("unsupported disc image: " + exe.canonicalName
                        + " size mismatch (need Forza Horizon 2 USA disc, media 7C7779D1)");
            }
        }

        // Extract and SHA-256 verify the 3 executables first so an unsupported
        // ISO fails in seconds, then extract remaining files in sector order.
        Collections.sort(entries, new Comparator<IsoEntry>() {
            @Override
            public int compare(IsoEntry a, IsoEntry b) {
                boolean aExe = BASE_EXECUTABLES.containsKey(a.guestPath.toLowerCase(Locale.ROOT));
                boolean bExe = BASE_EXECUTABLES.containsKey(b.guestPath.toLowerCase(Locale.ROOT));
                if (aExe != bExe) return aExe ? -1 : 1;
                return Long.compare(a.sector, b.sector);
            }
        });

        long totalBytes = 0;
        long neededBytes = 0;
        for (IsoEntry entry : entries) {
            totalBytes += entry.size;
            File target = safeChild(gameDiscDir, entry.guestPath);
            boolean mustVerify = BASE_EXECUTABLES.containsKey(entry.guestPath.toLowerCase(Locale.ROOT));
            if (mustVerify || !target.isFile() || target.length() != entry.size) {
                neededBytes += entry.size;
            }
        }

        gameDiscDir.mkdirs();
        long usable = gameDiscDir.getUsableSpace();
        if (usable > 0 && neededBytes > usable - (256L << 20)) {
            throw new IOException("not enough free space to extract ISO ("
                    + formatSize(neededBytes) + " needed)");
        }

        incompleteMarker.getParentFile().mkdirs();
        new FileOutputStream(incompleteMarker).close();

        byte[] buffer = new byte[4 << 20];
        ByteBuffer bb = ByteBuffer.wrap(buffer);
        long done = 0;
        int count = entries.size();
        for (int i = 0; i < count; i++) {
            IsoEntry entry = entries.get(i);
            ExpectedFile exeSpec = BASE_EXECUTABLES.get(entry.guestPath.toLowerCase(Locale.ROOT));
            File target = safeChild(gameDiscDir, entry.guestPath);

            if (exeSpec == null && target.isFile() && target.length() == entry.size) {
                done += entry.size;
                if (listener != null) listener.onProgress(done, totalBytes, i + 1, count);
                continue;
            }

            if (exeSpec != null && target.isFile() && target.length() == entry.size) {
                if (exeSpec.sha256.equalsIgnoreCase(sha256File(target))) {
                    done += entry.size;
                    if (listener != null) listener.onProgress(done, totalBytes, i + 1, count);
                    continue;
                }
            }

            target.getParentFile().mkdirs();
            File part = new File(target.getPath() + ".part");
            MessageDigest md = exeSpec != null ? newSha256() : null;
            long position = header.partitionOffset + entry.sector * XDVDFS_SECTOR_SIZE;
            long remaining = entry.size;
            long fileBefore = done;

            try (OutputStream out = new FileOutputStream(part)) {
                while (remaining > 0) {
                    int toRead = (int) Math.min(remaining, buffer.length);
                    bb.clear();
                    bb.limit(toRead);
                    int read = channel.read(bb, position);
                    if (read <= 0) {
                        throw new EOFException("disc image ended unexpectedly while reading "
                                + entry.guestPath);
                    }
                    out.write(buffer, 0, read);
                    if (md != null) md.update(buffer, 0, read);
                    position += read;
                    remaining -= read;
                    done += read;
                    if (listener != null) listener.onProgress(done, totalBytes, i + 1, count);
                }
            } catch (IOException error) {
                part.delete();
                throw error;
            }

            if (part.length() != entry.size) {
                part.delete();
                throw new IOException("incomplete extraction of " + entry.guestPath);
            }
            if (exeSpec != null) {
                String actualHash = toHex(md.digest());
                if (!exeSpec.sha256.equalsIgnoreCase(actualHash)) {
                    part.delete();
                    throw new IOException("unsupported disc image: " + exeSpec.canonicalName
                            + " SHA-256 mismatch (need Forza Horizon 2 USA disc, media 7C7779D1)");
                }
            }
            if (target.exists() && !target.delete()) {
                part.delete();
                throw new IOException("cannot replace " + target.getName());
            }
            if (!part.renameTo(target)) {
                part.delete();
                throw new IOException("cannot finish " + target.getName());
            }
            done = fileBefore + entry.size;
        }

        incompleteMarker.delete();
        return count;
    }

    private static List<IsoEntry> listXdvdfsFiles(FileChannel channel, XdvdfsHeader header)
            throws IOException {
        List<IsoEntry> results = new ArrayList<>();
        Deque<DirTask> pending = new ArrayDeque<>();
        pending.push(new DirTask("", header.rootSector, header.rootSize));

        while (!pending.isEmpty()) {
            DirTask dir = pending.pop();
            if (dir.size == 0) continue;
            if (dir.size > MAX_DIR_TABLE_BYTES) {
                throw new IOException("XDVDFS directory table is unexpectedly large");
            }
            byte[] table = new byte[(int) dir.size];
            readFully(channel, header.partitionOffset + dir.sector * XDVDFS_SECTOR_SIZE,
                    table, 0, table.length);

            Deque<Integer> stack = new ArrayDeque<>();
            Set<Integer> seen = new HashSet<>();
            stack.push(0);
            while (!stack.isEmpty()) {
                int pos = stack.pop();
                if (!seen.add(pos) || pos < 0 || pos + 14 > table.length) continue;
                int left = u16LE(table, pos);
                int right = u16LE(table, pos + 2);
                if (left == 0xFFFF && right == 0xFFFF) continue;

                long start = u32LE(table, pos + 4);
                long length = u32LE(table, pos + 8);
                int attrs = table[pos + 12] & 0xFF;
                int nameLen = table[pos + 13] & 0xFF;
                if (pos + 14 + nameLen > table.length) continue;

                String name = new String(table, pos + 14, nameLen, StandardCharsets.ISO_8859_1);
                if (left != 0) stack.push(left * 4);
                if (right != 0) stack.push(right * 4);

                validateSegment(name);
                if (dir.prefix.isEmpty() && name.equalsIgnoreCase("$SystemUpdate")) {
                    continue;
                }
                String fullPath = dir.prefix + name;
                if ((attrs & 0x10) != 0) {
                    pending.push(new DirTask(fullPath + "/", start, length));
                } else {
                    results.add(new IsoEntry(fullPath, start, length));
                }
            }
        }
        return results;
    }

    // ---- Title Update v2 (.zip and STFS tu00000001_00000000) ------------

    static void importTitleUpdateZip(InputStream zipStream, File updateDir, File tempDir,
                                     File incompleteMarker, ProgressListener listener)
            throws IOException {
        if (listener != null) listener.onStatus("Scanning Title Update v2 archive…");
        tempDir.mkdirs();
        File stfsTemp = new File(tempDir, "tu2-stfs-" + System.nanoTime() + ".tmp");
        File stagingDir = new File(tempDir, "tu2-extracted-" + System.nanoTime());
        stagingDir.mkdirs();
        boolean foundStfs = false;
        Map<String, String> stagedRelPaths = new LinkedHashMap<>();
        Map<String, String> patchHashes = new HashMap<>();

        try (ZipInputStream zis = new ZipInputStream(zipStream)) {
            byte[] head = new byte[4];
            ZipEntry entry;
            while ((entry = zis.getNextEntry()) != null) {
                if (entry.isDirectory()) continue;
                String rel = normalizeZipPath(entry.getName());
                if (rel == null) continue;
                String name = baseName(rel);
                if (name == null) continue;
                String lowerName = name.toLowerCase(Locale.ROOT);

                int headRead = readUpTo(zis, head, 4);
                if (lowerName.equals(TU2_PACKAGE_NAME) || (headRead == 4 && isStfsMagic(head))) {
                    if (listener != null) listener.onStatus("Extracting Title Update v2 package…");
                    copyPrefixedAndHashStream(head, headRead, zis, stfsTemp, entry.getSize(), listener);
                    foundStfs = true;
                    break;
                }

                // Otherwise collect extracted TU2 payload files preserving relative paths.
                File out = safeChild(stagingDir, rel);
                out.getParentFile().mkdirs();
                String hash = copyPrefixedAndHashStream(head, headRead, zis, out, entry.getSize(), null);
                stagedRelPaths.put(rel, hash);
                if (TU2_REQUIRED_PATCHES.containsKey(lowerName)) {
                    patchHashes.put(lowerName, hash);
                }
            }

            if (foundStfs) {
                importTitleUpdateStfsFile(stfsTemp, updateDir, incompleteMarker, listener);
                return;
            }

            // Rebase extracted tree if files lived under a common top-level subfolder.
            String commonPrefix = findPrefixForFile(stagedRelPaths.keySet(), "default.xexp");
            if (commonPrefix != null && patchHashes.size() == TU2_REQUIRED_PATCHES.size()) {
                File effectiveRoot = commonPrefix.isEmpty()
                        ? stagingDir
                        : safeChild(stagingDir, commonPrefix.substring(0, commonPrefix.length() - 1));
                verifyStagedPatches(effectiveRoot);
                List<String> relFiles = new ArrayList<>();
                for (String rel : stagedRelPaths.keySet()) {
                    if (rel.startsWith(commonPrefix)) {
                        String trimmed = rel.substring(commonPrefix.length());
                        if (!trimmed.isEmpty()) relFiles.add(trimmed);
                    }
                }
                installStagedUpdateFiles(effectiveRoot, relFiles, updateDir, incompleteMarker, listener);
                return;
            }

            if (!patchHashes.isEmpty()) {
                List<String> missing = new ArrayList<>();
                for (ExpectedFile spec : TU2_REQUIRED_PATCHES.values()) {
                    if (!patchHashes.containsKey(spec.canonicalName.toLowerCase(Locale.ROOT))) {
                        missing.add(spec.canonicalName);
                    }
                }
                throw new IOException("TU2 ZIP is missing required files: " + join(missing, ", "));
            }

            throw new IOException("ZIP does not contain Forza Horizon 2 Title Update v2 ("
                    + TU2_PACKAGE_NAME + " or default.xexp)");
        } finally {
            stfsTemp.delete();
            deleteRecursive(stagingDir);
        }
    }

    static void importTitleUpdateStfsStream(InputStream in, File updateDir, File tempDir,
                                            File incompleteMarker, ProgressListener listener)
            throws IOException {
        tempDir.mkdirs();
        File stfsTemp = new File(tempDir, "tu2-stfs-" + System.nanoTime() + ".tmp");
        try {
            if (listener != null) listener.onStatus("Reading Title Update v2 package…");
            copyAndHashStream(in, stfsTemp, -1L, listener);
            importTitleUpdateStfsFile(stfsTemp, updateDir, incompleteMarker, listener);
        } finally {
            stfsTemp.delete();
        }
    }

    static void importTitleUpdateStfsFile(File stfsFile, File updateDir, File incompleteMarker,
                                          ProgressListener listener) throws IOException {
        if (listener != null) listener.onStatus("Verifying Title Update v2 STFS container…");
        File stagingDir = new File(updateDir.getParentFile(), "update.staging-" + System.nanoTime());
        stagingDir.mkdirs();
        try (FileInputStream fis = new FileInputStream(stfsFile);
             FileChannel channel = fis.getChannel()) {
            StfsReader reader = new StfsReader(channel);
            if (reader.titleId != FH2_TITLE_ID) {
                throw new IOException(String.format(Locale.ROOT,
                        "STFS package is for title %08X, not Forza Horizon 2 (4D530AA4)",
                        reader.titleId));
            }
            if (reader.mediaId != FH2_UPDATE_MEDIA_ID) {
                throw new IOException(String.format(Locale.ROOT,
                        "STFS package is for media %08X; Lavender Shift supports Title Update v2 (54FD9324)",
                        reader.mediaId));
            }

            if (listener != null) listener.onStatus("Unpacking Title Update v2 STFS container…");
            List<StfsEntry> entries = reader.listAllFiles();
            if (entries.isEmpty()) {
                throw new IOException("Title Update v2 STFS container holds no files");
            }

            long totalBytes = 0;
            for (StfsEntry entry : entries) {
                totalBytes += entry.length;
            }

            List<String> relPaths = new ArrayList<>();
            long done = 0;
            int count = entries.size();
            for (int i = 0; i < count; i++) {
                StfsEntry entry = entries.get(i);
                File out = safeChild(stagingDir, entry.path);
                out.getParentFile().mkdirs();
                String hash = reader.extractFile(entry, out);
                ExpectedFile patchSpec = TU2_REQUIRED_PATCHES.get(entry.path.toLowerCase(Locale.ROOT));
                if (patchSpec != null) {
                    verifyExpectedFile(patchSpec, out, hash);
                } else if (entry.path.equalsIgnoreCase(TU2_MEDIA_ZIP.canonicalName)) {
                    verifyExpectedFile(TU2_MEDIA_ZIP, out, hash);
                }
                relPaths.add(entry.path);
                done += entry.length;
                if (listener != null) listener.onProgress(done, totalBytes, i + 1, count);
            }

            verifyStagedPatches(stagingDir);
            installStagedUpdateFiles(stagingDir, relPaths, updateDir, incompleteMarker, listener);
        } finally {
            deleteRecursive(stagingDir);
        }
    }

    private static void verifyStagedPatches(File dir) throws IOException {
        for (ExpectedFile spec : TU2_REQUIRED_PATCHES.values()) {
            File file = new File(dir, spec.canonicalName);
            if (!file.isFile()) {
                throw new IOException("Title Update v2 is missing " + spec.canonicalName);
            }
            verifyExpectedFile(spec, file, sha256File(file));
        }
        File mediaZip = new File(dir, TU2_MEDIA_ZIP.canonicalName);
        if (mediaZip.isFile()) {
            verifyExpectedFile(TU2_MEDIA_ZIP, mediaZip, sha256File(mediaZip));
        }
    }

    private static void verifyExpectedFile(ExpectedFile spec, File file, String actualSha256)
            throws IOException {
        if (file.length() != spec.size || !spec.sha256.equalsIgnoreCase(actualSha256)) {
            throw new IOException("Title Update v2 file failed SHA-256 verification: " + spec.canonicalName);
        }
    }

    private static void installStagedUpdateFiles(File stagingDir, List<String> relPaths,
                                                 File updateDir, File incompleteMarker,
                                                 ProgressListener listener) throws IOException {
        if (listener != null) listener.onStatus("Installing Title Update v2…");
        updateDir.mkdirs();
        incompleteMarker.getParentFile().mkdirs();
        new FileOutputStream(incompleteMarker).close();

        long total = 0;
        for (String rel : relPaths) {
            File src = safeChild(stagingDir, rel);
            if (src.isFile()) total += src.length();
        }
        long done = 0;
        int count = relPaths.size();
        for (int i = 0; i < count; i++) {
            String rel = relPaths.get(i);
            File src = safeChild(stagingDir, rel);
            if (!src.isFile()) continue;
            File dst = safeChild(updateDir, rel);
            dst.getParentFile().mkdirs();
            File part = new File(dst.getPath() + ".part");
            try (InputStream in = new FileInputStream(src);
                 OutputStream out = new FileOutputStream(part)) {
                byte[] buf = new byte[1 << 17];
                for (int read; (read = in.read(buf)) > 0; ) {
                    out.write(buf, 0, read);
                }
            }
            if (part.length() != src.length()) {
                part.delete();
                throw new IOException("incomplete write of " + rel);
            }
            if (dst.exists() && !dst.delete()) {
                part.delete();
                throw new IOException("cannot replace " + rel);
            }
            if (!part.renameTo(dst)) {
                part.delete();
                throw new IOException("cannot install " + rel);
            }
            done += src.length();
            if (listener != null) listener.onProgress(done, total, i + 1, count);
        }
        incompleteMarker.delete();
    }

    // ---- STFS reader (Xbox 360 LIVE / PIRS / CON) -----------------------

    private static final class StfsRawEntry {
        final String name;
        final boolean isDir;
        final boolean contiguous;
        final int startBlock;
        final int parentIndex;
        final long length;

        StfsRawEntry(String name, boolean isDir, boolean contiguous, int startBlock,
                     int parentIndex, long length) {
            this.name = name;
            this.isDir = isDir;
            this.contiguous = contiguous;
            this.startBlock = startBlock;
            this.parentIndex = parentIndex;
            this.length = length;
        }
    }

    private static final class StfsEntry {
        final String path;
        final int startBlock;
        final long length;
        final boolean contiguous;

        StfsEntry(String path, int startBlock, long length, boolean contiguous) {
            this.path = path;
            this.startBlock = startBlock;
            this.length = length;
            this.contiguous = contiguous;
        }
    }

    private static final class StfsReader {
        private final FileChannel channel;
        private final long dataBaseOffset;
        private final int mediaId;
        private final int titleId;
        private final boolean readOnlyFormat;
        private final boolean rootActiveIndex;
        private final int blocksPerHashTable;
        private final int blockStep0;
        private final int blockStep1;
        private final int fileTableBlockCount;
        private final int fileTableStartBlock;
        private final int totalBlockCount;
        private final Map<Long, byte[]> hashCache = new HashMap<>();

        StfsReader(FileChannel channel) throws IOException {
            this.channel = channel;
            if (channel.size() < 0x971A) {
                throw new IOException("file is too small to be an Xbox 360 STFS container");
            }
            byte[] hdr = new byte[0x3B0];
            readFully(channel, 0, hdr, 0, hdr.length);
            if (!isStfsMagic(hdr)) {
                throw new IOException("not an Xbox 360 STFS container (missing LIVE/PIRS/CON magic)");
            }
            long headerSize = u32BE(hdr, 0x340) & 0xFFFFFFFFL;
            this.dataBaseOffset = (headerSize + (STFS_BLOCK_SIZE - 1L)) & ~(STFS_BLOCK_SIZE - 1L);
            this.mediaId = u32BE(hdr, 0x354);
            this.titleId = u32BE(hdr, 0x360);

            int volumeType = u32BE(hdr, 0x3A9);
            if (volumeType != 0) {
                throw new IOException("unsupported XContent volume type (expected STFS)");
            }

            // StfsVolumeDescriptor at offset 0x379 (length 0x24)
            int vd = 0x379;
            if ((hdr[vd] & 0xFF) != 0x24) {
                throw new IOException("invalid STFS volume descriptor length");
            }
            int flags = hdr[vd + 2] & 0xFF;
            this.readOnlyFormat = (flags & 1) != 0;
            this.rootActiveIndex = (flags & 2) != 0;
            this.blocksPerHashTable = readOnlyFormat ? 1 : 2;
            this.blockStep0 = STFS_L0_BLOCKS + blocksPerHashTable;
            this.blockStep1 = STFS_L1_BLOCKS + (STFS_L0_BLOCKS + 1) * blocksPerHashTable;
            this.fileTableBlockCount = u16LE(hdr, vd + 3);
            this.fileTableStartBlock = u24LE(hdr, vd + 5);
            this.totalBlockCount = u32BE(hdr, vd + 28);
        }

        List<StfsEntry> listAllFiles() throws IOException {
            List<StfsRawEntry> rawEntries = new ArrayList<>();
            byte[] dirBlock = new byte[STFS_BLOCK_SIZE];
            int blockIndex = fileTableStartBlock;
            for (int b = 0; b < fileTableBlockCount; b++) {
                long offset = blockToOffset(blockIndex);
                readFully(channel, offset, dirBlock, 0, STFS_BLOCK_SIZE);
                boolean doneTable = false;
                for (int m = 0; m < 64; m++) {
                    int off = m * 0x40;
                    if (dirBlock[off] == 0) {
                        doneTable = true;
                        break;
                    }
                    int flags = dirBlock[off + 40] & 0xFF;
                    int nameLen = flags & 0x3F;
                    boolean contiguous = (flags & 0x40) != 0;
                    boolean isDir = (flags & 0x80) != 0;
                    String name = new String(dirBlock, off, nameLen, StandardCharsets.ISO_8859_1);
                    int startBlock = u24LE(dirBlock, off + 47);
                    int parentIndex = (short) u16BE(dirBlock, off + 50);
                    long length = u32BE(dirBlock, off + 52) & 0xFFFFFFFFL;
                    rawEntries.add(new StfsRawEntry(name, isDir, contiguous, startBlock, parentIndex, length));
                }
                if (doneTable) break;
                blockIndex = nextBlock(blockIndex);
                if (blockIndex == STFS_END_OF_CHAIN) break;
            }

            List<StfsEntry> files = new ArrayList<>();
            for (int i = 0; i < rawEntries.size(); i++) {
                StfsRawEntry raw = rawEntries.get(i);
                if (raw.isDir) continue;
                List<String> parts = new ArrayList<>();
                parts.add(raw.name);
                int parent = raw.parentIndex;
                int guard = 0;
                while (parent != -1 && parent >= 0 && parent < rawEntries.size() && guard++ < 64) {
                    StfsRawEntry parentEntry = rawEntries.get(parent);
                    parts.add(parentEntry.name);
                    parent = parentEntry.parentIndex;
                }
                Collections.reverse(parts);
                for (String seg : parts) {
                    validateSegment(seg);
                }
                files.add(new StfsEntry(join(parts, "/"), raw.startBlock, raw.length, raw.contiguous));
            }
            return files;
        }

        String extractFile(StfsEntry entry, File outputFile) throws IOException {
            MessageDigest md = newSha256();
            byte[] blockBuf = new byte[STFS_BLOCK_SIZE];
            long remaining = entry.length;
            int blockIndex = entry.startBlock;
            try (OutputStream out = new FileOutputStream(outputFile)) {
                while (remaining > 0 && blockIndex != STFS_END_OF_CHAIN) {
                    int toCopy = (int) Math.min(STFS_BLOCK_SIZE, remaining);
                    readFully(channel, blockToOffset(blockIndex), blockBuf, 0, toCopy);
                    out.write(blockBuf, 0, toCopy);
                    md.update(blockBuf, 0, toCopy);
                    remaining -= toCopy;
                    if (remaining > 0) {
                        if (entry.contiguous) {
                            blockIndex = blockIndex + 1;
                        } else {
                            blockIndex = nextBlock(blockIndex);
                        }
                    }
                }
            }
            if (remaining != 0) {
                outputFile.delete();
                throw new IOException("truncated STFS block chain for " + entry.path);
            }
            return toHex(md.digest());
        }

        private long blockToOffset(long blockIndex) {
            long base = STFS_L0_BLOCKS;
            long block = blockIndex;
            for (int i = 0; i < 3; i++) {
                block += ((blockIndex + base) / base) * blocksPerHashTable;
                if (blockIndex < base) break;
                base *= STFS_L0_BLOCKS;
            }
            return dataBaseOffset + (block << 12);
        }

        private long hashBlockOffset(int blockIndex, int level) {
            long block;
            if (level == 0) {
                if (blockIndex < STFS_L0_BLOCKS) {
                    block = 0;
                } else {
                    block = (long) (blockIndex / STFS_L0_BLOCKS) * blockStep0;
                    block += (long) ((blockIndex / STFS_L1_BLOCKS) + 1) * blocksPerHashTable;
                    if (blockIndex >= STFS_L1_BLOCKS) {
                        block += blocksPerHashTable;
                    }
                }
            } else if (level == 1) {
                if (blockIndex < STFS_L1_BLOCKS) {
                    block = blockStep0;
                } else {
                    block = (long) (blockIndex / STFS_L1_BLOCKS) * blockStep1 + blocksPerHashTable;
                }
            } else {
                block = blockStep1;
            }
            return dataBaseOffset + (block << 12);
        }

        private int nextBlock(int blockIndex) throws IOException {
            long l0Offset = hashBlockOffset(blockIndex, 0);
            byte[] l0Table = hashCache.get(l0Offset);
            if (l0Table == null) {
                int secondaryOffset = rootActiveIndex ? STFS_BLOCK_SIZE : 0;
                if (readOnlyFormat) {
                    secondaryOffset = 0;
                } else if (totalBlockCount > STFS_L0_BLOCKS) {
                    long l1Offset = hashBlockOffset(blockIndex, 1);
                    byte[] l1Table = hashCache.get(l1Offset);
                    if (l1Table == null) {
                        if (totalBlockCount > STFS_L1_BLOCKS) {
                            long l2Offset = hashBlockOffset(blockIndex, 2);
                            byte[] l2Table = hashCache.get(l2Offset);
                            if (l2Table == null) {
                                l2Table = new byte[STFS_BLOCK_SIZE];
                                readFully(channel, l2Offset + secondaryOffset, l2Table, 0, STFS_BLOCK_SIZE);
                                hashCache.put(l2Offset, l2Table);
                            }
                            int rec2 = (blockIndex / STFS_L1_BLOCKS) % STFS_L0_BLOCKS;
                            int info2 = u32BE(l2Table, rec2 * 24 + 20);
                            secondaryOffset = (info2 & 0x40000000) != 0 ? STFS_BLOCK_SIZE : 0;
                        }
                        l1Table = new byte[STFS_BLOCK_SIZE];
                        readFully(channel, l1Offset + secondaryOffset, l1Table, 0, STFS_BLOCK_SIZE);
                        hashCache.put(l1Offset, l1Table);
                    }
                    int rec1 = (blockIndex / STFS_L0_BLOCKS) % STFS_L0_BLOCKS;
                    int info1 = u32BE(l1Table, rec1 * 24 + 20);
                    secondaryOffset = (info1 & 0x40000000) != 0 ? STFS_BLOCK_SIZE : 0;
                }
                l0Table = new byte[STFS_BLOCK_SIZE];
                readFully(channel, l0Offset + secondaryOffset, l0Table, 0, STFS_BLOCK_SIZE);
                hashCache.put(l0Offset, l0Table);
            }
            int rec0 = blockIndex % STFS_L0_BLOCKS;
            int info0 = u32BE(l0Table, rec0 * 24 + 20);
            return info0 & 0xFFFFFF;
        }
    }

    // ---- Helpers --------------------------------------------------------

    private static int readUpTo(InputStream in, byte[] dst, int count) throws IOException {
        int off = 0;
        while (off < count) {
            int r = in.read(dst, off, count - off);
            if (r <= 0) break;
            off += r;
        }
        return off;
    }

    private static String copyPrefixedAndHashStream(byte[] prefix, int prefixLen, InputStream in,
                                                    File dest, long expectedTotal,
                                                    ProgressListener listener) throws IOException {
        MessageDigest md = newSha256();
        byte[] buf = new byte[1 << 17];
        long written = 0;
        try (OutputStream out = new FileOutputStream(dest)) {
            if (prefixLen > 0) {
                out.write(prefix, 0, prefixLen);
                md.update(prefix, 0, prefixLen);
                written += prefixLen;
            }
            for (int read; (read = in.read(buf)) > 0; ) {
                out.write(buf, 0, read);
                md.update(buf, 0, read);
                written += read;
                if (listener != null && expectedTotal > 0) {
                    listener.onProgress(Math.min(written, expectedTotal), expectedTotal, 1, 1);
                }
            }
        }
        return toHex(md.digest());
    }

    private static String copyAndHashStream(InputStream in, File dest, long expectedTotal,
                                            ProgressListener listener) throws IOException {
        return copyPrefixedAndHashStream(null, 0, in, dest, expectedTotal, listener);
    }

    static String sha256File(File file) throws IOException {
        MessageDigest md = newSha256();
        byte[] buf = new byte[1 << 18];
        try (InputStream in = new FileInputStream(file)) {
            for (int read; (read = in.read(buf)) > 0; ) {
                md.update(buf, 0, read);
            }
        }
        return toHex(md.digest());
    }

    private static MessageDigest newSha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException error) {
            throw new IllegalStateException(error);
        }
    }

    private static String toHex(byte[] digest) {
        char[] hex = "0123456789ABCDEF".toCharArray();
        char[] out = new char[digest.length * 2];
        for (int i = 0; i < digest.length; i++) {
            int v = digest[i] & 0xFF;
            out[i * 2] = hex[v >>> 4];
            out[i * 2 + 1] = hex[v & 0x0F];
        }
        return new String(out);
    }

    private static void readFully(FileChannel channel, long position, byte[] dst, int off, int len)
            throws IOException {
        ByteBuffer bb = ByteBuffer.wrap(dst, off, len);
        long pos = position;
        while (bb.hasRemaining()) {
            int read = channel.read(bb, pos);
            if (read <= 0) {
                throw new EOFException("unexpected end of file at offset " + pos);
            }
            pos += read;
        }
    }

    private static boolean startsWith(byte[] data, byte[] prefix) {
        if (data.length < prefix.length) return false;
        for (int i = 0; i < prefix.length; i++) {
            if (data[i] != prefix[i]) return false;
        }
        return true;
    }

    private static int u16LE(byte[] b, int off) {
        return (b[off] & 0xFF) | ((b[off + 1] & 0xFF) << 8);
    }

    private static int u16BE(byte[] b, int off) {
        return ((b[off] & 0xFF) << 8) | (b[off + 1] & 0xFF);
    }

    private static int u24LE(byte[] b, int off) {
        return (b[off] & 0xFF) | ((b[off + 1] & 0xFF) << 8) | ((b[off + 2] & 0xFF) << 16);
    }

    private static long u32LE(byte[] b, int off) {
        return (b[off] & 0xFFL)
                | ((b[off + 1] & 0xFFL) << 8)
                | ((b[off + 2] & 0xFFL) << 16)
                | ((b[off + 3] & 0xFFL) << 24);
    }

    private static int u32BE(byte[] b, int off) {
        return ((b[off] & 0xFF) << 24)
                | ((b[off + 1] & 0xFF) << 16)
                | ((b[off + 2] & 0xFF) << 8)
                | (b[off + 3] & 0xFF);
    }

    private static void validateSegment(String name) throws IOException {
        if (name.isEmpty() || name.equals(".") || name.equals("..")
                || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0 || name.indexOf(':') >= 0) {
            throw new IOException("unsafe archive path segment: " + name);
        }
        for (int i = 0; i < name.length(); i++) {
            if (name.charAt(i) < 32) {
                throw new IOException("unsafe archive path character");
            }
        }
    }

    private static File safeChild(File root, String guestPath) throws IOException {
        String normalized = guestPath.replace('\\', '/');
        String[] parts = normalized.split("/");
        File current = root;
        for (String part : parts) {
            validateSegment(part);
            current = new File(current, part);
        }
        String rootCanon = root.getCanonicalPath();
        String childCanon = current.getCanonicalPath();
        if (!childCanon.startsWith(rootCanon + File.separator)) {
            throw new IOException("path escapes destination: " + guestPath);
        }
        return current;
    }

    private static String normalizeZipPath(String zipEntryName) {
        if (zipEntryName == null) return null;
        String norm = zipEntryName.replace('\\', '/');
        while (norm.startsWith("/")) norm = norm.substring(1);
        if (norm.isEmpty() || norm.contains("..") || norm.contains(":")) return null;
        return norm;
    }

    private static String baseName(String zipEntryName) {
        if (zipEntryName == null) return null;
        String norm = zipEntryName.replace('\\', '/');
        if (norm.contains("..") || norm.startsWith("/") || norm.contains(":")) return null;
        int slash = norm.lastIndexOf('/');
        String name = slash >= 0 ? norm.substring(slash + 1) : norm;
        return name.isEmpty() ? null : name;
    }

    private static String findPrefixForFile(Set<String> paths, String fileName) {
        for (String path : paths) {
            if (path.equalsIgnoreCase(fileName)) return "";
        }
        for (String path : paths) {
            int slash = path.lastIndexOf('/');
            if (slash >= 0 && path.substring(slash + 1).equalsIgnoreCase(fileName)) {
                return path.substring(0, slash + 1);
            }
        }
        return null;
    }

    private static void deleteRecursive(File file) {
        if (file == null || !file.exists()) return;
        if (file.isDirectory()) {
            File[] children = file.listFiles();
            if (children != null) {
                for (File child : children) deleteRecursive(child);
            }
        }
        file.delete();
    }

    private static String join(List<String> items, String sep) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < items.size(); i++) {
            if (i > 0) sb.append(sep);
            sb.append(items.get(i));
        }
        return sb.toString();
    }

    private static String formatSize(long bytes) {
        if (bytes >= (1L << 30)) return String.format(Locale.ROOT, "%.1f GB", bytes / (double) (1L << 30));
        if (bytes >= (1L << 20)) return String.format(Locale.ROOT, "%.1f MB", bytes / (double) (1L << 20));
        return String.format(Locale.ROOT, "%.1f KB", bytes / 1024.0);
    }
}
