package com.btgw.host

import android.content.Context
import android.content.res.AssetManager
import java.io.File

/** Copy the packaged web trees out of the APK into filesDir so the host can open them. */
internal object WebAssets {
    data class Roots(val web: File, val apps: File?, val imports: File)

    fun prepare(context: Context): Roots {
        val stamp = context.assets.open("btgw-stamp.txt").bufferedReader().use { it.readText() }
        val stampFile = File(context.filesDir, "btgw-stamp.txt")
        val www = File(context.filesDir, "www")
        val apps = File(context.filesDir, "apps")
        val current = if (stampFile.isFile) stampFile.readText() else ""
        if (current != stamp || !File(www, "index.html").isFile) {
            www.deleteRecursively()
            apps.deleteRecursively()
            // Older builds unpacked the printer tree on its own.
            File(context.filesDir, "printer").deleteRecursively()
            copyTree(context.assets, "www", www)
            if ((context.assets.list("apps") ?: emptyArray()).isNotEmpty()) {
                copyTree(context.assets, "apps", apps)
            }
            stampFile.writeText(stamp)
        }
        val imports = File(context.filesDir, "imports")
        imports.mkdirs()
        val appsRoot = if (apps.isDirectory && (apps.list()?.isNotEmpty() == true)) apps else null
        return Roots(www, appsRoot, imports)
    }

    private fun copyTree(assets: AssetManager, assetPath: String, dest: File) {
        val kids = assets.list(assetPath) ?: return
        if (kids.isEmpty()) {
            dest.parentFile?.mkdirs()
            assets.open(assetPath).use { input ->
                dest.outputStream().use { input.copyTo(it) }
            }
            return
        }
        dest.mkdirs()
        for (name in kids) {
            copyTree(assets, "$assetPath/$name", File(dest, name))
        }
    }
}
