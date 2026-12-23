package com.psprecomp.umdplayer;

public final class UmdNative {
    static {
        System.loadLibrary("avcodec_atrac3p");
        System.loadLibrary("umdplayer_jni");
    }

    public interface ExtractCallback {
        /** Return true to cancel extraction. */
        boolean onProgress(long doneBytes, long totalBytes, String currentFile);
    }

    public static native String   openDiscFd(int fd, String displayName);
    public static native String   openDiscDir(String dirPath);
    /**
     * Validate & extract a UMD Video ISO to destRoot/<catalog_id>/.
     * Returns null on success (writes extracted path into outDir[0]),
     * "WRONG_ISO" if not a UMD Video ISO, or an error string.
     */
    public static native String   extractIsoFd(int fd, String destRoot,
                                               ExtractCallback cb, String[] outDir);
    public static native void     closeDisc();

    public static native String   getTitle();
    public static native String   getDiscId();
    public static native String   getSystemVer();
    public static native String   getRcoName();
    public static native boolean  isAudioDisc();

    public static native byte[]   getIcon0Png();
    public static native byte[]   getPic1Png();
    public static native int      getRcoImageCount();
    public static native String   getRcoImageName(int index);
    public static native byte[]   getRcoImagePng(int index);

    public static native int      getClipCount();
    public static native int      getMainClipIndex();
    public static native String   getClipName(int clipIdx);
    public static native double   getClipDurationSec(int clipIdx);
    public static native long     getClipMpsSize(int clipIdx);
    public static native long     getClipClpSize(int clipIdx);
    public static native int      getClipEpCount(int clipIdx);
    public static native String[] getClipStreams(int clipIdx);
    public static native String[] getClipAudioTracks(int clipIdx);
    public static native String[] getClipSubTracks(int clipIdx);

    public static native int      getPlaylistCount();
    public static native String   getPlaylistName(int index);
    public static native int      getPlaylistClipIndex(int index);
    public static native double   getPlaylistStartSec(int index);
    public static native double   getPlaylistDurationSec(int index);
    public static native int      getPlaylistMarkCount(int index);
    public static native double   getPlaylistMarkSec(int plIndex, int markIndex);
    public static native String   getPlaylistMarkName(int plIndex, int markIndex);

    public static native boolean  openStream(int clipIdx, int audioSubId, int subSubId, double startSec);
    public static native void     closeStream();
    public static native double   seekStream(double targetSec);
    public static native void     setTracks(int audioSubId, int subSubId);

    /**
     * Returns next demuxed packet bytes, filling outMeta[0..4]:
     *   [0] type: 0=EOF, 1=H264 Annex-B AU, 2=PCM S16 stereo, 3=PNG subtitle
     *   [1] ptsUs
     *   [2] video: isKey (0/1); sub: durUs
     *   [3] audio: sampleRate; sub: subX
     *   [4] audio: channels; sub: subY
     */
    public static native byte[]   nextPacket(long[] outMeta);
    public static native int      nextPacketDirect(java.nio.ByteBuffer directBuf, long[] outMeta);

    /**
     * Render one frame of the Rust PSP-inspired startup animation into a
     * 480x272 ARGB_8888 Bitmap.
     */
    public static native void     renderSplashFrame(android.graphics.Bitmap dst, float timeSec);

    /**
     * Synthesize the Rust PSP-inspired stereo startup chime (interleaved S16 PCM L/R).
     */
    public static native short[]  synthSplashAudio(int numFrames, int sampleRate);

    /**
     * Synthesize the Rust-PSP easter egg fanfare (interleaved S16 PCM L/R).
     */
    public static native short[]  synthEasterEggFanfare(int numFrames, int sampleRate);

    /**
     * Return an ARGB8888 rainbow color from the Rust-PSP color wheel.
     */
    public static native int      getEasterEggColor(int step);

    /**
     * Synthesize the seamless ambient stereo credits music loop (interleaved S16 PCM L/R).
     */
    public static native short[]  synthCreditsMusic(int numFrames, int sampleRate);

    /**
     * Decode a RIFF/WAVE ATRAC3+ SND0.AT3 file into a loop-trimmed stereo S16 PCM array.
     * outMeta[0] = sampleRate, outMeta[1] = channels (2), outMeta[2] = frameCount.
     */
    public static native short[]  decodeSnd0At3(String filePath, int[] outMeta);

    private UmdNative() {}
}
