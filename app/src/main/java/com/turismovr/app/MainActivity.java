package com.turismovr.app;

import android.Manifest;
import android.app.NativeActivity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.provider.OpenableColumns;
import android.util.Log;
import android.view.WindowManager;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;

/**
 * Quest 3 OpenXR NativeActivity entrypoint for TurismoVR.
 * Ensures the zero-permission app-scoped external directory exists for gt1.bin,
 * custom_decals, and custom_music, and provides native Quest Files pickers
 * (ACTION_OPEN_DOCUMENT) for importing custom car logos and MP3/WAV tracks.
 */
public class MainActivity extends NativeActivity {
    private static final String TAG = "TurismoVR";
    public static final String PRIMARY_DISC_SUBPATH = "gt1.bin";
    public static final String FALLBACK_DISC_RELATIVE = "TurismoVR/gt1.bin";
    private static final int REQ_READ_EXTERNAL_STORAGE = 1001;
    private static final int REQ_PICK_DECAL_IMAGE = 2001;
    private static final int REQ_PICK_MUSIC_FILE = 2002;
    private static final int MAX_DECAL_DIM_PX = 1024;

    static {
        try {
            System.loadLibrary("openxr_loader");
        } catch (UnsatisfiedLinkError ignored) {
            // Loader may be resolved via DT_NEEDED when turismovr loads.
        }
    }

    private String resolvedPrimaryPath = "/sdcard/Android/data/com.turismovr.app/files/gt1.bin";
    private String resolvedFallbackPath = "/sdcard/TurismoVR/gt1.bin";
    private final Object importLock = new Object();
    private String pendingImportedDecalPath = "";
    private String pendingImportedMusicPath = "";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        ensureDiscDirectories();
        maybeRequestFallbackStoragePermission();
        super.onCreate(savedInstanceState);
    }

    public boolean isDemoModeRequested() {
        Intent intent = getIntent();
        return intent != null && intent.getBooleanExtra("demo_mode", false);
    }

    private void ensureDiscDirectories() {
        File extFiles = getExternalFilesDir(null);
        if (extFiles != null) {
            if (!extFiles.exists()) {
                extFiles.mkdirs();
            }
            new File(extFiles, "custom_decals").mkdirs();
            new File(extFiles, "custom_music").mkdirs();
            resolvedPrimaryPath = new File(extFiles, PRIMARY_DISC_SUBPATH).getAbsolutePath();
        }
        File extStorage = Environment.getExternalStorageDirectory();
        if (extStorage != null) {
            resolvedFallbackPath = new File(extStorage, FALLBACK_DISC_RELATIVE).getAbsolutePath();
        }
    }

    private void maybeRequestFallbackStoragePermission() {
        File primary = new File(resolvedPrimaryPath);
        if (primary.exists() && primary.canRead()) {
            return;
        }
        if (checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE)
                != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(
                    new String[]{Manifest.permission.READ_EXTERNAL_STORAGE},
                    REQ_READ_EXTERNAL_STORAGE);
        }
    }

    public String getPrimaryDiscPath() {
        return resolvedPrimaryPath;
    }

    public String getFallbackDiscPath() {
        return resolvedFallbackPath;
    }

    public void openCustomDecalPicker() {
        runOnUiThread(() -> {
            try {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("image/*");
                intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[]{
                        "image/png", "image/jpeg", "image/webp", "image/bmp"
                });
                startActivityForResult(intent, REQ_PICK_DECAL_IMAGE);
            } catch (Exception e) {
                Log.w(TAG, "Failed to launch Quest image picker: " + e.getMessage());
            }
        });
    }

    public void openCustomMusicPicker() {
        runOnUiThread(() -> {
            try {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("audio/*");
                intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[]{
                        "audio/mpeg", "audio/mp3", "audio/wav", "audio/x-wav"
                });
                startActivityForResult(intent, REQ_PICK_MUSIC_FILE);
            } catch (Exception e) {
                Log.w(TAG, "Failed to launch Quest audio picker: " + e.getMessage());
            }
        });
    }

    public String pollImportedDecalPath() {
        synchronized (importLock) {
            String out = pendingImportedDecalPath;
            pendingImportedDecalPath = "";
            return out;
        }
    }

    public String pollImportedMusicPath() {
        synchronized (importLock) {
            String out = pendingImportedMusicPath;
            pendingImportedMusicPath = "";
            return out;
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null || data.getData() == null) {
            return;
        }
        final Uri uri = data.getData();
        if (requestCode == REQ_PICK_DECAL_IMAGE) {
            new Thread(() -> importDecalImageUri(uri), "ImportDecalThread").start();
        } else if (requestCode == REQ_PICK_MUSIC_FILE) {
            new Thread(() -> importMusicFileUri(uri), "ImportMusicThread").start();
        }
    }

    private String queryDisplayName(Uri uri, String fallbackName) {
        Cursor cursor = null;
        try {
            cursor = getContentResolver().query(
                    uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null);
            if (cursor != null && cursor.moveToFirst()) {
                int idx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (idx >= 0) {
                    String name = cursor.getString(idx);
                    if (name != null && !name.trim().isEmpty()) {
                        return name.trim();
                    }
                }
            }
        } catch (Exception ignored) {
        } finally {
            if (cursor != null) {
                cursor.close();
            }
        }
        return fallbackName;
    }

    private static String sanitizeStem(String rawName, String fallbackStem) {
        int dot = rawName.lastIndexOf('.');
        String stem = (dot > 0) ? rawName.substring(0, dot) : rawName;
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < stem.length() && sb.length() < 48; ++i) {
            char c = stem.charAt(i);
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-') {
                sb.append(c);
            } else if (c == ' ') {
                sb.append('_');
            }
        }
        return sb.length() > 0 ? sb.toString() : fallbackStem;
    }

    private void importDecalImageUri(Uri uri) {
        File extFiles = getExternalFilesDir(null);
        if (extFiles == null) {
            return;
        }
        File outDir = new File(extFiles, "custom_decals");
        outDir.mkdirs();

        String rawName = queryDisplayName(uri, "custom_logo.png");
        String stem = sanitizeStem(rawName, "custom_logo");
        File outFile = new File(outDir, stem + ".png");

        Bitmap decoded = null;
        Bitmap scaled = null;
        try (InputStream in = getContentResolver().openInputStream(uri)) {
            if (in == null) {
                return;
            }
            decoded = BitmapFactory.decodeStream(in);
            if (decoded == null) {
                Log.w(TAG, "BitmapFactory failed to decode selected decal image");
                return;
            }
            int w = decoded.getWidth();
            int h = decoded.getHeight();
            Bitmap toSave = decoded;
            if (w > MAX_DECAL_DIM_PX || h > MAX_DECAL_DIM_PX) {
                float ratio = Math.min((float) MAX_DECAL_DIM_PX / w, (float) MAX_DECAL_DIM_PX / h);
                int nw = Math.max(1, Math.round(w * ratio));
                int nh = Math.max(1, Math.round(h * ratio));
                scaled = Bitmap.createScaledBitmap(decoded, nw, nh, true);
                toSave = scaled;
            }
            try (FileOutputStream fos = new FileOutputStream(outFile)) {
                if (toSave.compress(Bitmap.CompressFormat.PNG, 95, fos)) {
                    fos.flush();
                    synchronized (importLock) {
                        pendingImportedDecalPath = outFile.getAbsolutePath();
                    }
                    Log.i(TAG, "Imported custom decal PNG: " + outFile.getAbsolutePath());
                }
            }
        } catch (Exception e) {
            Log.w(TAG, "Error importing custom decal image: " + e.getMessage());
        } finally {
            if (scaled != null && scaled != decoded) {
                scaled.recycle();
            }
            if (decoded != null) {
                decoded.recycle();
            }
        }
    }

    private void importMusicFileUri(Uri uri) {
        File extFiles = getExternalFilesDir(null);
        if (extFiles == null) {
            return;
        }
        File outDir = new File(extFiles, "custom_music");
        outDir.mkdirs();

        String rawName = queryDisplayName(uri, "custom_track.mp3");
        String lower = rawName.toLowerCase();
        String ext = lower.endsWith(".wav") ? ".wav" : ".mp3";
        String stem = sanitizeStem(rawName, "custom_track");
        File outFile = new File(outDir, stem + ext);

        try (InputStream in = getContentResolver().openInputStream(uri);
             FileOutputStream fos = new FileOutputStream(outFile)) {
            if (in == null) {
                return;
            }
            byte[] buf = new byte[16384];
            int n;
            while ((n = in.read(buf)) > 0) {
                fos.write(buf, 0, n);
            }
            fos.flush();
            synchronized (importLock) {
                pendingImportedMusicPath = outFile.getAbsolutePath();
            }
            Log.i(TAG, "Imported custom music file: " + outFile.getAbsolutePath());
        } catch (Exception e) {
            Log.w(TAG, "Error importing custom music file: " + e.getMessage());
        }
    }
}
