/*
 * web_pages.c — HTML page content generators (chunked HTTP responses)
 * Ported from Arduino functions.ino — same UI layout and design.
 *
 * Strategy: use httpd_resp_sendstr_chunk() for all static HTML and
 * small snprintf buffers (max 256 bytes) for dynamic values only.
 */
#include "web_pages.h"
#include "web_assets.h"
#include <stdio.h>

/* ======================== HELPER: Send page header ======================== */

static void send_page_start(httpd_req_t *req, const char *title)
{
    httpd_resp_set_type(req, "text/html");

    httpd_resp_sendstr_chunk(req, "<!DOCTYPE html><html lang='en'><head>"
        "<meta charset='UTF-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>");

    /* Title — separately to keep buffer small */
    char buf[64];
    snprintf(buf, sizeof(buf), "<title>%s</title>", title);
    httpd_resp_sendstr_chunk(req, buf);

    httpd_resp_sendstr_chunk(req, WEB_CSS);
    httpd_resp_sendstr_chunk(req, WEB_SCRIPT);
    httpd_resp_sendstr_chunk(req, WEB_BODY_OPEN);
}

static void send_page_end(httpd_req_t *req)
{
    httpd_resp_sendstr_chunk(req, WEB_FOOTER);
    httpd_resp_sendstr_chunk(req, NULL);  /* Terminate chunked response */
}

/* ======================== HOME PAGE (Configuration Dashboard) ======================== */

void web_send_home_page(httpd_req_t *req, pankha_ctx_t *ctx)
{
    send_page_start(req, "Dashboard - TVM Pankha");
    char buf[256];

    /* Status card */
    httpd_resp_sendstr_chunk(req,
        "<div class='container'>"
        "<div class='status-card'>"
        "<div class='status-badge config'>&#9881; CONFIGURATION MODE</div>"
        "<h2>Configuration Dashboard</h2>"
        "<p>Full configuration and testing available. Switch to Run Mode for continuous operation.</p>"
        "</div>");

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);

    /* Quick stats */
    httpd_resp_sendstr_chunk(req, "<div class='quick-stats'>");

    snprintf(buf, sizeof(buf),
        "<div class='stat-card'><div class='stat-value'>%lu</div>"
        "<div class='stat-label'>Pull Time (ms)</div></div>",
        (unsigned long)ctx->settings.pull_time_ms);
    httpd_resp_sendstr_chunk(req, buf);

    snprintf(buf, sizeof(buf),
        "<div class='stat-card'><div class='stat-value'>%lu</div>"
        "<div class='stat-label'>Release Time (ms)</div></div>",
        (unsigned long)ctx->settings.release_time_ms);
    httpd_resp_sendstr_chunk(req, buf);

    snprintf(buf, sizeof(buf),
        "<div class='stat-card'><div class='stat-value'>%.1f%%</div>"
        "<div class='stat-label'>Min Amplitude</div></div>",
        ctx->settings.min_amp_pct);
    httpd_resp_sendstr_chunk(req, buf);

    snprintf(buf, sizeof(buf),
        "<div class='stat-card'><div class='stat-value'>%.1f%%</div>"
        "<div class='stat-label'>Max Amplitude</div></div>",
        ctx->settings.max_amp_pct);
    httpd_resp_sendstr_chunk(req, buf);

    httpd_resp_sendstr_chunk(req, "</div>");  /* close quick-stats */

    /* Speed profiles preview */
    httpd_resp_sendstr_chunk(req,
        "<div class='settings-card'>"
        "<h3>&#9881; Speed Profiles Preview</h3>"
        "<div style='display:flex;flex-direction:column;gap:1rem'>");

    for (int i = 0; i < 3; i++) {
        const char *rgba[] = {"0,191,165", "38,198,218", "255,112,67"};
        const char *colors[] = {"#00bfa5", "#26c6da", "#ff7043"};
        snprintf(buf, sizeof(buf),
            "<div style='padding:1rem;background:rgba(%s,0.1);"
            "border-radius:8px;border-left:4px solid %s'>",
            rgba[i], colors[i]);
        httpd_resp_sendstr_chunk(req, buf);

        snprintf(buf, sizeof(buf),
            "<strong>Speed %d:</strong> Pull %lums | Release %lums | Amp: %.1f%%"
            "</div>",
            i + 1,
            (unsigned long)ctx->settings.speeds[i].pull_ms,
            (unsigned long)ctx->settings.speeds[i].release_ms,
            ctx->settings.speeds[i].max_amp_pct);
        httpd_resp_sendstr_chunk(req, buf);
    }

    xSemaphoreGive(ctx->mutex);

    httpd_resp_sendstr_chunk(req, "</div></div>");  /* close speed preview card */

    /* Action buttons */
    httpd_resp_sendstr_chunk(req,
        "<div class='action-buttons'>"
        "<a href='/waveform' class='btn btn-primary'>&#128200; Waveform Settings</a>"
        "<a href='/speed' class='btn btn-success'>&#9881; Speed Settings</a>"
        "</div>");

    /* Switch to Run Mode section */
    httpd_resp_sendstr_chunk(req,
        "<div style='margin:2rem 0;padding:2rem;background:var(--surface-card);"
        "border-radius:12px;border:2px solid var(--secondary);text-align:center'>"
        "<h3>&#9654; Ready for Continuous Operation</h3>"
        "<p style='margin:1rem 0'>Switch to Run Mode for continuous waveform generation.</p>");
    httpd_resp_sendstr_chunk(req,
        "<div style='margin:1.5rem 0'>"
        "<a href='/switchmode' class='btn' style='background:linear-gradient(135deg,#26c6da,#0097a7);"
        "color:white;padding:1.2rem 3rem;font-size:1.2rem;text-decoration:none;"
        "display:inline-block'>&#9654; Enter Run Mode</a>"
        "</div>"
        "<p style='color:var(--on-surface-muted);font-size:0.9rem'>"
        "&#128241; Switch modes without touching the device</p>"
        "</div>"
        
        "<!-- OTA Section -->"
        "<div style='margin-top:2rem;padding:2rem;background:rgba(255,255,255,0.03);"
        "border-radius:12px;border:1px dashed #333;text-align:center'>"
        "<h3 style='color:var(--primary);margin-bottom:1rem'>&#8682; Firmware Update</h3>"
        "<p style='color:var(--on-surface-muted);margin-bottom:1.5rem'>Upload a new firmware binary (.bin)</p>"
        "<div id='otaStatus' style='font-weight:bold;margin-bottom:1rem;display:none'></div>"
        "<div id='otaPrg' style='width:100%;height:8px;background:#222;border-radius:4px;margin:1rem 0;display:none'>"
        "<div id='otaBar' style='width:0%;height:100%;background:var(--primary);border-radius:4px;transition:width 0.3s'></div>"
        "</div>"
        "<input type='file' id='otaFile' accept='.bin' style='display:none' onchange='onFileSelect()'>"
        "<button id='selectBtn' onclick=\"document.getElementById('otaFile').click()\" class='btn small' "
        "style='background:transparent;border:1px solid var(--primary);color:var(--primary);padding:0.8rem 2rem'>"
        "Select Binary</button>"
        "<button id='uploadBtn' onclick='uploadFirmware()' class='btn small' "
        "style='margin-left:1rem;display:none;padding:0.8rem 2rem'>Start Update</button>"
        "</div>");

    httpd_resp_sendstr_chunk(req, "</div>");  /* close container */
    send_page_end(req);
}

/* ======================== RUN MODE PAGE ======================== */

void web_send_run_page(httpd_req_t *req, pankha_ctx_t *ctx)
{
    send_page_start(req, "Run Mode - TVM Pankha");
    char buf[256];

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);
    int cur_speed = ctx->current_speed;

    httpd_resp_sendstr_chunk(req,
        "<div class='container'>"
        "<div class='page-header'>"
        "<h1>Run Mode Control</h1>"
        "<p class='subtitle'>Select speed profile for waveform generation</p>"
        "</div>");

    /* Status card */
    const char *profile_colors[] = {"#00bfa5", "#26c6da", "#ff7043"};
    const char *cur_color = profile_colors[cur_speed > 0 && cur_speed <= 3 ? cur_speed - 1 : 0];

    httpd_resp_sendstr_chunk(req,
        "<div class='status-card'>"
        "<div class='status-badge run'>&#9654; RUN MODE ACTIVE</div>"
        "<p>Waveform is actively generating. Select a speed profile to apply immediately.</p>");
    snprintf(buf, sizeof(buf),
        "<p><strong>Current Profile:</strong> <span id='currentProfile' "
        "style='color:%s;font-weight:bold'>Speed %d</span></p>"
        "</div>",
        cur_color, cur_speed);
    httpd_resp_sendstr_chunk(req, buf);

    /* Speed profile buttons */
    httpd_resp_sendstr_chunk(req,
        "<div class='settings-card'>"
        "<h3>&#9881; Select Speed Profile</h3>"
        "<div style='display:flex;flex-direction:column;gap:1.5rem;margin:2rem 0'>");

    for (int i = 0; i < 3; i++) {
        const char *btn_colors[] = {"#00bfa5", "#26c6da", "#ff7043"};
        const char *bg_rgbas[] = {
            "rgba(0,191,165,0.1)", "rgba(38,198,218,0.1)", "rgba(255,112,67,0.1)"
        };

        snprintf(buf, sizeof(buf),
            "<div><button onclick='selectSpeed(%d)' class='btn' style='width:100%%;"
            "background:%s;color:%s;border:2px solid %s;padding:1.5rem;font-size:1.3rem'>",
            i + 1, bg_rgbas[i], btn_colors[i], btn_colors[i]);
        httpd_resp_sendstr_chunk(req, buf);

        snprintf(buf, sizeof(buf), "Speed Profile %d</button>", i + 1);
        httpd_resp_sendstr_chunk(req, buf);

        snprintf(buf, sizeof(buf),
            "<div style='text-align:center;margin-top:0.5rem'>"
            "<small>Pull: %lums | Release: %lums | Amp: %.1f%%</small>"
            "</div></div>",
            (unsigned long)ctx->settings.speeds[i].pull_ms,
            (unsigned long)ctx->settings.speeds[i].release_ms,
            ctx->settings.speeds[i].max_amp_pct);
        httpd_resp_sendstr_chunk(req, buf);
    }

    xSemaphoreGive(ctx->mutex);

    httpd_resp_sendstr_chunk(req, "</div>");  /* close buttons container */

    /* Switch to Config section */
    httpd_resp_sendstr_chunk(req,
        "<div style='margin-top:2rem;padding:2rem;background:var(--surface-card);"
        "border-radius:12px;border:2px solid var(--primary);text-align:center'>"
        "<h3>&#9881; Switch to Configuration Mode</h3>"
        "<p style='margin:1rem 0'>Need to adjust settings or run tests?</p>");
    httpd_resp_sendstr_chunk(req,
        "<div style='margin:1.5rem 0'>"
        "<a href='/switchmode' class='btn' style='background:linear-gradient(135deg,#00bfa5,#009688);"
        "color:white;padding:1.2rem 3rem;font-size:1.2rem;text-decoration:none;"
        "display:inline-block'>&#9881; Enter Configuration Mode</a>"
        "</div></div>");

    httpd_resp_sendstr_chunk(req, "</div>");  /* close settings-card */

    /* Speed selection and OTA JavaScript */
    httpd_resp_sendstr_chunk(req,
        "<script>"
        "function onFileSelect(){"
        "  var f=document.getElementById('otaFile').files[0];"
        "  if(f){"
        "    document.getElementById('otaStatus').textContent=f.name;"
        "    document.getElementById('otaStatus').style.display='block';"
        "    document.getElementById('uploadBtn').style.display='inline-block';"
        "  }"
        "}"
        "function uploadFirmware(){"
        "  var f=document.getElementById('otaFile').files[0];"
        "  if(!f)return;"
        "  var btn=document.getElementById('uploadBtn');"
        "  var s=document.getElementById('otaStatus');"
        "  var bar=document.getElementById('otaBar');"
        "  var wrap=document.getElementById('otaPrg');"
        "  btn.disabled=true;btn.textContent='Uploading...';"
        "  wrap.style.display='block';"
        "  var xhr=new XMLHttpRequest();"
        "  xhr.open('POST','/update',true);"
        "  xhr.upload.onprogress=function(e){"
        "    if(e.lengthComputable){"
        "      var p=Math.round((e.loaded/e.total)*100);"
        "      bar.style.width=p+'%';"
        "      s.textContent='Uploading: '+p+'%';"
        "    }"
        "  };"
        "  xhr.onload=function(){"
        "    if(xhr.status===200){"
        "      s.style.color='#00bfa5';s.innerHTML='&#9989; Success! Rebooting...';"
        "      showMsg('Update successful! Device is rebooting...','success');"
        "      setTimeout(function(){location.reload();},5000);"
        "    }else{"
        "      s.style.color='#ff7043';s.textContent='Error: '+xhr.statusText;"
        "      btn.disabled=false;btn.textContent='Retry Upload';"
        "      showMsg('Update failed!','error');"
        "    }"
        "  };"
        "  xhr.onerror=function(){"
        "    s.style.color='#ff7043';s.textContent='Network Error';"
        "    btn.disabled=false;btn.textContent='Retry Upload';"
        "  };"
        "  xhr.send(f);"
        "}"
        "function selectSpeed(n){"
        "  var btn=event.target.closest('button');"
        "  var orig=btn.innerHTML;"
        "  btn.innerHTML='Applying...';"
        "  btn.disabled=true;"
        "  document.getElementById('currentProfile').textContent='Speed '+n;"
        "  document.getElementById('currentProfile').style.color="
        "    n===1?'#00bfa5':n===2?'#26c6da':'#ff7043';"
        "  fetch('/setspeed?speed='+n)"
        "    .then(function(r){return r.text();})"
        "    .then(function(d){showMsg('Speed Profile '+n+' applied!','success');})"
        "    .catch(function(e){showMsg('Failed: '+e.message,'error');})"
        "    .finally(function(){btn.innerHTML=orig;btn.disabled=false;});"
        "}");
    httpd_resp_sendstr_chunk(req,
        "function showMsg(t,type){"
        "  var e=document.querySelector('.smsg');if(e)e.remove();"
        "  var m=document.createElement('div');m.className='smsg';"
        "  m.style.cssText='position:fixed;top:20px;left:20px;right:20px;padding:1rem;"
        "border-radius:8px;z-index:1000;text-align:center;font-weight:bold;"
        "box-shadow:0 4px 20px rgba(0,0,0,0.3)';"
        "  m.textContent=t;"
        "  m.style.background=type==='success'?'rgba(0,191,165,0.9)':'rgba(239,68,68,0.9)';"
        "  m.style.color='white';"
        "  document.body.appendChild(m);"
        "  setTimeout(function(){m.style.opacity='0';m.style.transition='opacity 0.5s';"
        "    setTimeout(function(){m.remove();},500);},3000);"
        "}"
        "</script>");

    httpd_resp_sendstr_chunk(req, "</div>");  /* close container */
    send_page_end(req);
}

/* ======================== WAVEFORM / TEST SETTINGS PAGE ======================== */

void web_send_waveform_page(httpd_req_t *req, pankha_ctx_t *ctx)
{
    send_page_start(req, "Waveform Settings - TVM Pankha");
    char buf[256];

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);

    httpd_resp_sendstr_chunk(req,
        "<div class='container'>"
        "<div class='page-header'>"
        "<h1>Waveform Settings</h1>"
        "<p class='subtitle'>Configure DAC waveform parameters and test output</p>"
        "</div>"
        "<div class='settings-card'>"
        "<form method='POST' action='/savewaveform'>");

    /* Min amplitude */
    httpd_resp_sendstr_chunk(req,
        "<div class='settings-group'>"
        "<h3>&#128200; Minimum Amplitude</h3>"
        "<div class='form-group'>"
        "<label>Minimum Amplitude (%)</label>"
        "<div class='input-wrapper'>");
    snprintf(buf, sizeof(buf),
        "<input type='number' step='0.01' min='0' max='100' name='min_amp' "
        "id='min_amp' value='%.1f' required>",
        ctx->settings.min_amp_pct);
    httpd_resp_sendstr_chunk(req, buf);
    httpd_resp_sendstr_chunk(req,
        "<span class='input-suffix'>%</span>"
        "</div></div>");

    /* Set Min Amp button */
    httpd_resp_sendstr_chunk(req,
        "<div class='form-group'>"
        "<button type='button' onclick='setMinAmp()' class='btn' "
        "style='background:rgba(0,191,165,0.1);color:#00bfa5;"
        "border:2px solid #00bfa5;width:100%'>"
        "&#9889; Set Minimum Amplitude Now</button>"
        "<small>Sets DAC to current minimum value immediately</small>"
        "</div>");

    /* Save Min Amp button */
    httpd_resp_sendstr_chunk(req,
        "<div class='form-group'>"
        "<button type='button' onclick='saveMinAmp()' class='btn' "
        "style='background:rgba(38,198,218,0.1);color:#26c6da;"
        "border:2px solid #26c6da;width:100%'>"
        "&#128190; Save Minimum Amplitude</button>"
        "<small>Saves minimum value to settings</small>"
        "</div></div>");

    /* Max amplitude */
    httpd_resp_sendstr_chunk(req,
        "<div class='settings-group'>"
        "<h3>&#128200; Maximum Amplitude</h3>"
        "<div class='form-group'>"
        "<label>Maximum Amplitude (%)</label>"
        "<div class='input-wrapper'>");
    snprintf(buf, sizeof(buf),
        "<input type='number' step='0.01' min='0' max='100' name='max_amp' "
        "value='%.1f' required>",
        ctx->settings.max_amp_pct);
    httpd_resp_sendstr_chunk(req, buf);
    httpd_resp_sendstr_chunk(req,
        "<span class='input-suffix'>%</span>"
        "</div></div></div>");

    /* Pull time */
    httpd_resp_sendstr_chunk(req,
        "<div class='settings-group'>"
        "<h3>&#8593; Pull Phase</h3>"
        "<div class='form-group'>"
        "<label>Pull Time</label>"
        "<div class='input-wrapper'>");
    snprintf(buf, sizeof(buf),
        "<input type='number' step='1' min='10' max='5000' name='pull_time' "
        "value='%lu' required>",
        (unsigned long)ctx->settings.pull_time_ms);
    httpd_resp_sendstr_chunk(req, buf);
    httpd_resp_sendstr_chunk(req,
        "<span class='input-suffix'>ms</span>"
        "</div></div></div>");

    /* Release time */
    httpd_resp_sendstr_chunk(req,
        "<div class='settings-group'>"
        "<h3>&#8595; Release Phase</h3>"
        "<div class='form-group'>"
        "<label>Release Time</label>"
        "<div class='input-wrapper'>");
    snprintf(buf, sizeof(buf),
        "<input type='number' step='1' min='10' max='5000' name='release_time' "
        "value='%lu' required>",
        (unsigned long)ctx->settings.release_time_ms);
    httpd_resp_sendstr_chunk(req, buf);
    httpd_resp_sendstr_chunk(req,
        "<span class='input-suffix'>ms</span>"
        "</div></div></div>");

    /* Test cycles */
    httpd_resp_sendstr_chunk(req,
        "<div class='settings-group'>"
        "<h3>&#128248; Test Configuration</h3>"
        "<div class='form-group'>"
        "<label>Number of Test Cycles</label>"
        "<div class='input-wrapper'>");
    snprintf(buf, sizeof(buf),
        "<input type='number' step='1' min='1' max='10' name='num_cycles' "
        "value='%d' required>",
        ctx->settings.num_test_cycles);
    httpd_resp_sendstr_chunk(req, buf);
    httpd_resp_sendstr_chunk(req,
        "<span class='input-suffix'>cycles</span>"
        "</div>"
        "<small>Number of pull-release cycles to run when testing</small>"
        "</div></div>");

    xSemaphoreGive(ctx->mutex);

    /* Save button */
    httpd_resp_sendstr_chunk(req,
        "<div class='action-buttons'>"
        "<button type='submit' class='btn btn-primary'>&#128190; Save All Settings</button>"
        "</div></form></div>");

    /* Test Now card */
    httpd_resp_sendstr_chunk(req,
        "<div class='settings-card'>"
        "<h3>&#9654; Test Controls</h3>"
        "<p>Run a test with the current settings:</p>"
        "<div class='action-buttons'>"
        "<a href='/testnow' class='btn btn-success' "
        "style='font-size:1.2rem;padding:1.5rem 3rem'>"
        "&#9654; Start Test Now</a>");
    httpd_resp_sendstr_chunk(req,
        "<a href='/' class='btn' style='background:rgba(255,255,255,0.1);"
        "color:var(--on-surface)'>&#8592; Back to Dashboard</a>"
        "</div></div>");

    /* JavaScript for min amp buttons */
    httpd_resp_sendstr_chunk(req,
        "<script>"
        "function setMinAmp(){"
        "  var v=document.getElementById('min_amp').value;"
        "  if(v>=0&&v<=100){"
        "    fetch('/setminamp?value='+v).then(function(r){return r.text();})"
        "      .then(function(){alert('Minimum amplitude set to '+v+'%');})"
        "      .catch(function(){alert('Error setting minimum amplitude');});"
        "  }else{alert('Please enter a valid value between 0 and 100');}"
        "}");
    httpd_resp_sendstr_chunk(req,
        "function saveMinAmp(){"
        "  var v=document.getElementById('min_amp').value;"
        "  if(v>=0&&v<=100){"
        "    fetch('/saveminamp?value='+v).then(function(r){return r.text();})"
        "      .then(function(){alert('Minimum amplitude saved as '+v+'%');})"
        "      .catch(function(){alert('Error saving minimum amplitude');});"
        "  }else{alert('Please enter a valid value between 0 and 100');}"
        "}"
        "</script>");

    httpd_resp_sendstr_chunk(req, "</div>");  /* close container */
    send_page_end(req);
}

/* ======================== SPEED SETTINGS PAGE ======================== */

void web_send_speed_page(httpd_req_t *req, pankha_ctx_t *ctx)
{
    send_page_start(req, "Speed Settings - TVM Pankha");
    char buf[256];

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);

    httpd_resp_sendstr_chunk(req,
        "<div class='container'>"
        "<div class='page-header'>"
        "<h1>Speed Settings</h1>"
        "<p class='subtitle'>Configure speed profiles with amplitude settings</p>"
        "</div>"
        "<div class='settings-card'>"
        "<form method='POST' action='/savespeed'>"
        "<div class='settings-grid'>");

    /* Generate form for each speed profile */
    const char *profile_names[] = {"Speed Profile 1", "Speed Profile 2", "Speed Profile 3"};
    const char *param_prefixes[] = {"s1", "s2", "s3"};

    for (int i = 0; i < 3; i++) {
        /* Profile header */
        snprintf(buf, sizeof(buf),
            "<div class='settings-group'>"
            "<h3>&#9881; %s</h3>",
            profile_names[i]);
        httpd_resp_sendstr_chunk(req, buf);

        /* Pull time input */
        httpd_resp_sendstr_chunk(req,
            "<div class='form-group'>"
            "<label>Pull Time</label>"
            "<div class='input-wrapper'>");
        snprintf(buf, sizeof(buf),
            "<input type='number' step='1' min='10' max='5000' "
            "name='%s_pull' value='%lu' required>",
            param_prefixes[i], (unsigned long)ctx->settings.speeds[i].pull_ms);
        httpd_resp_sendstr_chunk(req, buf);
        httpd_resp_sendstr_chunk(req,
            "<span class='input-suffix'>ms</span>"
            "</div><small>Whole number (10-5000 ms)</small></div>");

        /* Release time input */
        httpd_resp_sendstr_chunk(req,
            "<div class='form-group'>"
            "<label>Release Time</label>"
            "<div class='input-wrapper'>");
        snprintf(buf, sizeof(buf),
            "<input type='number' step='1' min='10' max='5000' "
            "name='%s_release' value='%lu' required>",
            param_prefixes[i], (unsigned long)ctx->settings.speeds[i].release_ms);
        httpd_resp_sendstr_chunk(req, buf);
        httpd_resp_sendstr_chunk(req,
            "<span class='input-suffix'>ms</span>"
            "</div><small>Whole number (10-5000 ms)</small></div>");

        /* Max amplitude input */
        httpd_resp_sendstr_chunk(req,
            "<div class='form-group'>"
            "<label>Maximum Amplitude</label>"
            "<div class='input-wrapper'>");
        snprintf(buf, sizeof(buf),
            "<input type='number' step='0.1' min='0' max='100' "
            "name='%s_max_amp' value='%.1f' required>",
            param_prefixes[i], ctx->settings.speeds[i].max_amp_pct);
        httpd_resp_sendstr_chunk(req, buf);
        httpd_resp_sendstr_chunk(req,
            "<span class='input-suffix'>%</span>"
            "</div><small>Decimal allowed (0.0-100.0%)</small></div>");

        httpd_resp_sendstr_chunk(req, "</div>");  /* close settings-group */
    }

    xSemaphoreGive(ctx->mutex);

    httpd_resp_sendstr_chunk(req, "</div>");  /* close settings-grid */

    /* Save button + back link */
    httpd_resp_sendstr_chunk(req,
        "<div class='action-buttons'>"
        "<button type='submit' class='btn btn-primary'>&#128190; Save All Speed Settings</button>"
        "<a href='/' class='btn' style='background:rgba(255,255,255,0.1);"
        "color:var(--on-surface)'>&#8592; Back to Dashboard</a>"
        "</div></form></div>"  /* close settings-card */
        "</div>");  /* close container */

    send_page_end(req);
}

/* ======================== SUCCESS PAGE ======================== */

void web_send_success_page(httpd_req_t *req, const char *title,
                           const char *message, const char *back_url)
{
    send_page_start(req, title);
    char buf[256];

    httpd_resp_sendstr_chunk(req, "<div class='container'><div class='page-header'>");
    snprintf(buf, sizeof(buf), "<h1>&#10004; %s</h1>", title);
    httpd_resp_sendstr_chunk(req, buf);
    snprintf(buf, sizeof(buf), "<p class='subtitle'>%s</p></div>", message);
    httpd_resp_sendstr_chunk(req, buf);
    snprintf(buf, sizeof(buf),
        "<div class='action-buttons'>"
        "<a href='%s' class='btn btn-primary'>&#8592; Back</a>"
        "<a href='/' class='btn btn-success'>&#127968; Dashboard</a>"
        "</div></div>", back_url);
    httpd_resp_sendstr_chunk(req, buf);

    send_page_end(req);
}
