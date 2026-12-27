package com.fujimod.studio

import android.content.Context
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import kotlin.math.roundToInt

@Composable
internal fun KaizenLooks() {
    var open by rememberSaveable { mutableStateOf(false) }
    TextButton(onClick = { open = true }) { Text("Kaizen looks") }
    val scope = rememberCoroutineScope()
    if (!open) return
    val context = LocalContext.current
    val prefs = remember { context.getSharedPreferences("kaizen.halation.v1", Context.MODE_PRIVATE) }
    val values = remember {
        val defaults = context.assets.open("kaizen-looks.json").bufferedReader().use { JSONObject(it.readText()) }
        mutableStateMapOf<String, Int>().apply {
            for (name in defaults.keys()) {
                put(name, prefs.getInt(name, defaults.getInt(name)).coerceIn(0, 100))
            }
        }
    }
    var error by remember { mutableStateOf(false) }
    val export = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        if (uri != null) {
            val data = JSONObject(values.toMap()).toString(2)
            scope.launch {
                error = withContext(Dispatchers.IO) {
                    runCatching {
                        checkNotNull(context.contentResolver.openOutputStream(uri)).bufferedWriter().use { it.write(data) }
                    }.isFailure
                }
            }
        }
    }
    AlertDialog(
        onDismissRequest = { open = false },
        title = { Text("Kaizen looks") },
        text = {
            LazyColumn {
                item {
                    Text("Halation adds warm light around bright edges in JPEGs. Grain follows ISO automatically. Export the settings for your next Kaizen build.")
                    if (error) Text("Could not save looks", color = MaterialTheme.colorScheme.error)
                }
                items(values.keys.sorted(), key = { it }) { name ->
                    val value = values.getValue(name)
                    Text("$name  ·  $value%", Modifier.padding(top = 12.dp))
                    Slider(
                        value = value.toFloat(),
                        onValueChange = { values[name] = it.roundToInt() },
                        onValueChangeFinished = { prefs.edit().putInt(name, values.getValue(name)).apply() },
                        valueRange = 0f..100f, steps = 99,
                    )
                }
            }
        },
        confirmButton = { TextButton({ export.launch("kaizen-looks.json") }) { Text("Export looks") } },
        dismissButton = { TextButton({ open = false }) { Text("Done") } },
    )
}
