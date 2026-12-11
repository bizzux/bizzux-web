// SERVER ONLY. Which installer the download page and /api/screen-recorder/download serve.
// The file lives in the private Vercel Blob store (same BLOB_READ_WRITE_TOKEN as the other private blobs) and is handed out
// through our own route, so the public address never changes between releases: to ship a new version, upload the new
// installer to the store (allowOverwrite) and change these three lines.
import { head } from "@vercel/blob";

export const RELEASE = {
  version: "0.2.0",
  blobPath: "downloads/screen-recorder/BizzuxScreenRecorder-Setup-0.2.0.exe",
  fileName: "BizzuxScreenRecorder-Setup-0.2.0.exe",
};

export const blobToken = () => process.env.BLOB_READ_WRITE_TOKEN;

// { size } if the installer is in the store, otherwise null (never throws).
export async function installerInfo() {
  try {
    const h = await head(RELEASE.blobPath, { token: blobToken() });
    return { size: h.size };
  } catch {
    return null;
  }
}
