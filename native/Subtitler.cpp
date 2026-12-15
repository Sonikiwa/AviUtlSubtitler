#define UNICODE
#define _UNICODE
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
#include "plugin2.h"
#include "config2.h"
#include "SubtitleStyle.h"
#include "source.h"
#include <bcrypt.h>
#pragma comment(lib,"bcrypt.lib")

namespace fs = std::filesystem;
static EDIT_HANDLE* editor;
static HINSTANCE instance;
static HWND panel, status_label, run_button, cancel_button, model_box, device_box, hotwords_box;
static HWND layer_box, recovery_box;
static HWND style_box;
static fs::path app_data_path;
static std::vector<fs::path> style_paths;
static constexpr LPCWSTR SubtitleLayerName = L"AviUtlSubtitler 字幕";
static std::atomic<uint64_t> revision{0};
static std::atomic<bool> shutting_down{false};
static uint64_t serial = 0;
static constexpr UINT AudioReady = WM_APP + 73;
static fs::path last_folder;
struct Job {
    uint64_t id, revision;
    EDIT_INFO info{};
    int next, end;
    fs::path folder;
    source::File media;
    long long offset=0;
    fs::path published;
    FILE* wav = nullptr;
    uint32_t bytes = 0;
    HANDLE process = nullptr, process_job = nullptr;
    std::wstring model, device, hotwords;
    int target_layer = -1;
    bool recover_speech = false;
    std::string style_alias;
    ~Job() {
        if (wav) fclose(wav);
        // Closing the job terminates the worker and any child processes.
        if (process_job) CloseHandle(process_job);
        if (process) CloseHandle(process);
    }
};
static std::unique_ptr<Job> job;
struct AudioPacket {
    uint64_t id;
    int frame;
    std::vector<int16_t> samples;
};
struct RenderContext { HWND window; uint64_t id; };
static std::wstring control_text(HWND control) {
    wchar_t buffer[1024]{};
    GetWindowTextW(control, buffer, 1024);
    return buffer;
}
static void status(const std::wstring& text) { SetWindowTextW(status_label, text.c_str()); }
static void finish(const std::wstring& text) {
    if (job) last_folder = job->published.empty()?job->folder:job->published;
    job.reset();
    KillTimer(panel, 1);
    EnableWindow(run_button, TRUE);
    EnableWindow(cancel_button, FALSE);
    status(text);
}
static bool unchanged() {
    if (!job || revision.load() != job->revision) return false;
    EDIT_INFO now{};
    editor->get_edit_info(&now, sizeof(now));
    return now.scene_id == job->info.scene_id && now.rate == job->info.rate &&
        now.scale == job->info.scale && now.sample_rate == job->info.sample_rate &&
        now.width == job->info.width && now.height == job->info.height;
}
static void wav_header(FILE* file, uint32_t sample_rate, uint32_t bytes) {
    const uint32_t riff_size = bytes + 36, fmt_size = 16, byte_rate = sample_rate * 2;
    const uint16_t pcm = 1, channels = 1, align = 2, bits = 16;
    rewind(file);
    fwrite("RIFF", 1, 4, file); fwrite(&riff_size, 4, 1, file);
    fwrite("WAVEfmt ", 1, 8, file); fwrite(&fmt_size, 4, 1, file);
    fwrite(&pcm, 2, 1, file); fwrite(&channels, 2, 1, file);
    fwrite(&sample_rate, 4, 1, file); fwrite(&byte_rate, 4, 1, file);
    fwrite(&align, 2, 1, file); fwrite(&bits, 2, 1, file);
    fwrite("data", 1, 4, file); fwrite(&bytes, 4, 1, file);
}
static void audio_callback(void* param, int frame, const float* left, const float* right, int count) {
    std::unique_ptr<RenderContext> context(static_cast<RenderContext*>(param));
    if (shutting_down.load(std::memory_order_acquire)) return;
    auto packet = std::make_unique<AudioPacket>();
    packet->id = context->id;
    packet->frame = frame;
    if (left && count > 0) {
        packet->samples.resize(count);
        for (int i = 0; i < count; ++i) {
            float value = right ? (left[i] + right[i]) * .5f : left[i];
            packet->samples[i] = std::isfinite(value) ?
                static_cast<int16_t>(std::clamp(value, -1.f, 1.f) * 32767.f) : 0;
        }
    }
    if (!shutting_down.load(std::memory_order_acquire) &&
        PostMessageW(context->window, AudioReady, 0, reinterpret_cast<LPARAM>(packet.get())))
        packet.release();
}
static void request_audio() {
    if (shutting_down.load(std::memory_order_acquire)) return;
    if (!unchanged()) {
        finish(L"編集内容が変わったため中止しました。範囲を選び直して再実行してください。");
        return;
    }
    auto context = std::make_unique<RenderContext>(RenderContext{panel, job->id});
    if (!editor->rendering_scene_audio(job->next, context.get(), audio_callback)) {
        finish(L"音声を取得できません。再生・出力を停止して再実行してください。");
        return;
    }
    context.release();
    if ((job->next - job->info.select_range_start) % 30 == 0)
        status(L"選択範囲の音声を取得中: " + std::to_wstring(job->next - job->info.select_range_start + 1)
            + L" / " + std::to_wstring(job->end - job->info.select_range_start + 1) + L" フレーム");
}
static std::wstring quote(const std::wstring& argument) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (wchar_t c : argument) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        result += c;
    }
    result.append(slashes * 2, L'\\');
    return result + L"\"";
}
static fs::path plugin_directory() {
    wchar_t path[32768]{};
    GetModuleFileNameW(instance, path, 32768);
    return fs::path(path).parent_path();
}
static std::wstring utf8_to_wide(const std::string& text) {
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!count) return L"UTF-8形式の.objectファイルを選択してください。";
    std::wstring output(count, 0);
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), output.data(), count);
    return output;
}
static fs::path style_directory() {
    if (app_data_path.empty()) {
        wchar_t data[32768]{};
        GetEnvironmentVariableW(L"ProgramData", data, 32768);
        return fs::path(data) / L"aviutl2/Alias/AviUtlSubtitler";
    }
    return app_data_path / L"Alias/AviUtlSubtitler";
}
static fs::path selected_style() {
    auto index = SendMessageW(style_box, CB_GETCURSEL, 0, 0);
    return index > 0 && static_cast<size_t>(index) <= style_paths.size() ? style_paths[index - 1] : fs::path();
}
static void remember_style() {
    WritePrivateProfileStringW(L"Subtitler", L"style", selected_style().c_str(),
        (plugin_directory() / L"AviUtlSubtitler.ini").c_str());
}
static void refresh_styles(const fs::path& selected = {}) {
    style_paths.clear();
    auto directory = style_directory();
    std::error_code error;
    fs::directory_iterator entry(directory, fs::directory_options::skip_permission_denied, error), end;
    while (!error && entry != end) {
        if (entry->is_regular_file(error) && _wcsicmp(entry->path().extension().c_str(), L".object") == 0)
            style_paths.push_back(entry->path());
        entry.increment(error);
    }
    std::sort(style_paths.begin(), style_paths.end());
    if (!selected.empty() && std::find(style_paths.begin(), style_paths.end(), selected) == style_paths.end())
        style_paths.push_back(selected);
    SendMessageW(style_box, CB_RESETCONTENT, 0, 0);
    SendMessageW(style_box, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"標準（サイズ50・中央揃え）"));
    int chosen = 0;
    for (size_t i = 0; i < style_paths.size(); ++i) {
        auto label = style_paths[i].stem().wstring();
        SendMessageW(style_box, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (style_paths[i] == selected) chosen = static_cast<int>(i) + 1;
    }
    SendMessageW(style_box, CB_SETCURSEL, chosen, 0);
}
static std::string load_style(const fs::path& path) {
    if (!fs::is_regular_file(path) || fs::file_size(path) > 2 * 1024 * 1024)
        throw std::runtime_error("プリセットを読み込めません。2MB以下の.objectを選択してください。");
    std::ifstream file(path, std::ios::binary);
    std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (!file || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, source.data(), static_cast<int>(source.size()), nullptr, 0))
        throw std::runtime_error("UTF-8形式の.objectファイルを選択してください。");
    return normalize_subtitle_style(source);
}
static fs::path style_file_dialog(bool save) {
    auto directory = style_directory();
    fs::create_directories(directory);
    wchar_t path[32768]{};
    if (save) wcscpy_s(path, L"字幕スタイル.object");
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog); dialog.hwndOwner = panel;
    dialog.lpstrFilter = L"AviUtl2 オブジェクト (*.object)\0*.object\0\0";
    dialog.lpstrFile = path; dialog.nMaxFile = 32768;
    dialog.lpstrInitialDir = directory.c_str(); dialog.lpstrDefExt = L"object";
    dialog.lpstrTitle = save ? L"字幕の見た目を保存" : L"字幕プリセットを読み込み";
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
        (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    bool success = save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
    if (!success && CommDlgExtendedError()) throw std::runtime_error("ファイル選択画面を開けませんでした。");
    return success ? fs::path(path) : fs::path();
}
static void choose_style() {
    if (job) { status(L"プリセットの変更は文字起こし完了後に行ってください。"); return; }
    auto path = style_file_dialog(false);
    if (path.empty()) return;
    load_style(path); // Validate before remembering it.
    refresh_styles(path); remember_style();
    status(L"次の字幕に「" + path.stem().wstring() + L"」を適用します。");
}
struct FocusStyle { std::string source; };
static void capture_style(void* param, EDIT_SECTION* section) {
    auto& captured = *static_cast<FocusStyle*>(param);
    if (section->get_selected_object_num() > 1) return;
    auto object = section->get_focus_object();
    if (!object && section->get_selected_object_num() == 1) object = section->get_selected_object(0);
    if (!object || section->count_object_effect(object, L"テキスト") != 1) return;
    LPCSTR alias = section->get_object_alias(object);
    if (alias) captured.source = alias;
}
static void save_style() {
    if (job) { status(L"プリセットの保存は文字起こし完了後に行ってください。"); return; }
    FocusStyle captured;
    if (!editor->call_read_section_param(&captured, capture_style) || captured.source.empty()) {
        status(L"AviUtl2で見た目を整えたテキスト1個を選択してから保存してください。"); return;
    }
    auto source = normalize_subtitle_style(captured.source);
    auto path = style_file_dialog(true);
    if (path.empty()) return;
    auto temporary = path; temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << source; file.close();
        if (!file) { fs::remove(temporary); throw std::runtime_error("プリセットを書き込めませんでした。"); }
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(temporary); throw std::runtime_error("プリセットを保存できませんでした。");
    }
    refresh_styles(path); remember_style();
    status(L"プリセットを保存しました: " + path.wstring());
}
static void launch_worker() {
    wav_header(job->wav, job->info.sample_rate, job->bytes);
    bool failed = ferror(job->wav) != 0;
    if (fclose(job->wav)) failed = true;
    job->wav = nullptr;
    if (failed) { finish(L"一時音声を保存できません。空き容量を確認してください。"); return; }
    auto directory = plugin_directory();
    auto ini = directory / L"AviUtlSubtitler.ini";
    wchar_t python[32768]{}, worker[32768]{};
    GetPrivateProfileStringW(L"Subtitler", L"python", L"", python, 32768, ini.c_str());
    GetPrivateProfileStringW(L"Subtitler", L"worker", L"", worker, 32768, ini.c_str());
    if (!fs::is_regular_file(python) || !fs::is_regular_file(worker)) {
        finish(L"Python設定が見つかりません。install_plugin.ps1を実行してください。"); return;
    }
    auto command = quote(python) + L" -u " + quote(worker) + L" " + quote((job->folder / L"audio.wav").wstring())
        + L" " + quote((job->folder / L"captions.tsv").wstring()) + L" --fps "
        + std::to_wstring(job->info.rate) + L"/" + std::to_wstring(job->info.scale)
        + L" --model " + quote(job->model) + L" --device " + quote(job->device)
        + L" --hotwords " + quote(job->hotwords);
    if (job->recover_speech) command += L" --recover-speech";
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = CreateFileW((job->folder / L"worker.log").c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &sa, OPEN_EXISTING, 0, nullptr);
    if (log == INVALID_HANDLE_VALUE || input == INVALID_HANDLE_VALUE) {
        if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
        if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
        finish(L"ログファイルを作成できません。"); return;
    }
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = startup.hStdError = log; startup.hStdInput = input;
    PROCESS_INFORMATION process{};
    job->process_job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    bool launched = job->process_job && SetInformationJobObject(job->process_job,
        JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
        CreateProcessW(python, command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, directory.c_str(), &startup, &process);
    CloseHandle(log); CloseHandle(input);
    if (!launched) { finish(L"文字起こしを起動できません。Pythonの設定を確認してください。"); return; }
    job->process = process.hProcess;
    if (!AssignProcessToJobObject(job->process_job, process.hProcess)) {
        TerminateProcess(process.hProcess, 1); CloseHandle(process.hThread);
        finish(L"文字起こしプロセスの管理を開始できません。"); return;
    }
    ResumeThread(process.hThread); CloseHandle(process.hThread);
    SetTimer(panel, 1, 400, nullptr);
    status(L"文字起こし中（初回はモデルをダウンロードします）。ログを開いて進行を確認できます。");
}
struct Caption { int start, end; std::string text; };
struct Insert { std::vector<Caption> captions; int layer = -1, count = 0; std::wstring error; };
static void identify_media(void* param, EDIT_SECTION* section) {
    auto& task=*static_cast<Job*>(param);
    source::Scan scan;
    scan.info=task.info;
    scan.first=task.next;scan.last=task.end;
    source::collect(&scan,section);
    source::File file;
    if(source::aligned(scan,file,task.offset))task.media=file;
}

static bool write_link(const fs::path& tsv) {
    std::ifstream input(tsv,std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(input)),{});
    unsigned char hash[32]{};
    if(bytes.empty()||bytes.size()>100000000 ||
        BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,reinterpret_cast<PUCHAR>(bytes.data()),
                   static_cast<ULONG>(bytes.size()),hash,32)<0)return false;
    std::ostringstream info;
    info<<"AviUtlCut1\n"<<job->media.path.u8string()<<'\n'<<job->media.size<<'\n'<<job->media.stamp<<'\n'
        <<job->info.rate<<'\n'<<job->info.scale<<'\n'<<job->info.select_range_start<<'\n'
        <<job->end<<'\n'<<job->offset<<'\n';
    for(auto x:hash)info<<"0123456789abcdef"[x>>4]<<"0123456789abcdef"[x&15];
    auto text=info.str();
    auto path=tsv.native()+L".cutlink";
    auto h=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)return false;
    DWORD written=0;
    bool ok=WriteFile(h,text.data(),static_cast<DWORD>(text.size()),&written,nullptr)&&written==text.size()&&FlushFileBuffers(h);
    CloseHandle(h);
    if(!ok)DeleteFileW(path.c_str());
    return ok;
}
static std::wstring save_caption_log() {
    auto tsv=job->folder/L"captions.tsv";
    source::File now;
    if(!now.load(job->media.path)||!(now==job->media))job->media={};
    auto base=caption_logs::archive_root();
    auto archived=base/job->folder.filename()/L"captions.tsv";
    bool saved=caption_logs::archive(tsv,base);
    bool linked=saved&&write_link(archived);
    std::wstring note;
    if(saved)job->published=archived.parent_path();
    if(!job->media.path.empty()&&caption_logs::sidecar(tsv,job->media.path)){
        auto path=job->media.path.native()+L".subtitler-"+job->folder.filename().native()+L".tsv";
        bool side=write_link(path);
        if(!saved)job->published=job->media.path.parent_path();
        return note+std::wstring(L" TSVは元素材の隣に履歴保存：")+path+((side||linked)?L"":L"（対応情報なし）");
    }
    return note+std::wstring(job->media.path.empty()?L" 素材を1件に特定できません。":L" 素材の隣に保存できません。")
        +(saved?L" TSVは履歴保存：":L" 永続保存失敗。TSVは一時保存のみ：")+(saved?archived:tsv).native()
        +(!linked&&saved?L"（対応情報なし）":L"");
}

static fs::path log_folder() {
    if (!last_folder.empty() && caption_logs::plain_path(last_folder)) return last_folder;
    return caption_logs::latest_caption_log(caption_logs::archive_root(), caption_logs::temporary_root());
}

static void insert_captions(void* param, EDIT_SECTION* section) {
    auto& result = *static_cast<Insert*>(param);
    if (!unchanged()) { result.error = L"編集内容が変わったため追加しませんでした。再実行してください。"; return; }
    result.layer = job->target_layer;
    if (result.layer < 0) {
        for (int layer = 0; layer <= job->info.layer_max; ++layer) {
            LPCWSTR name = section->get_layer_name(layer);
            if (name && std::wstring(name) == SubtitleLayerName) { result.layer = layer; break; }
        }
    }
    if (result.layer < 0) {
        for (int layer = 0; layer <= job->info.layer_max + 1; ++layer) {
            if (!section->get_layer_lock(layer) && !section->get_layer_name(layer) && !section->find_object(layer, 0)) {
                result.layer = layer; break;
            }
        }
    }
    if (result.layer < 0) { result.error = L"字幕用の空きレイヤーがありません。"; return; }
    if (section->get_layer_lock(result.layer)) { result.error = L"出力先レイヤーのロックを解除してください。"; return; }
    std::vector<OBJECT_HANDLE> replaced;
    int cursor = job->info.select_range_start;
    while (cursor <= job->end) {
        auto object = section->find_object(result.layer, cursor);
        if (!object) break;
        auto position = section->get_object_layer_frame(object);
        if (position.start > job->end) break;
        if (position.end < cursor || !section->count_object_effect(object, L"テキスト")) {
            result.error = L"出力先に字幕以外のオブジェクトがあります。別のレイヤーを指定してください。"; return;
        }
        if (position.start < job->info.select_range_start || position.end > job->end) {
            result.error = L"選択範囲の境界をまたぐ字幕があります。その字幕の始まりと終わりを含めて範囲を選んでください。"; return;
        }
        replaced.push_back(object);
        if (position.end == INT_MAX) break;
        cursor = position.end + 1;
    }
    // Validate every collision before replacing anything; all changes share one Undo.
    for (auto object : replaced) section->delete_object(object);
    if (!section->get_layer_name(result.layer)) section->set_layer_name(result.layer, SubtitleLayerName);
    for (const auto& c : result.captions) {
        // Keep recognized text out of alias syntax; SDK sets the value afterwards.
        std::string alias = job->style_alias.empty() ? "[Object]\n[Object.0]\neffect.name=テキスト\nサイズ=50.00\n文字揃え=中央揃え[中]\n"
            "文字毎に個別オブジェクト=1\nオブジェクトの長さを自動調節=0\nテキスト=字幕\n[Object.1]\neffect.name=標準描画\nY="
            + std::to_string(job->info.height * .38) + "\n" : job->style_alias;
        auto object = section->create_object_from_alias(alias.c_str(), result.layer,
            job->info.select_range_start + c.start, c.end - c.start + 1);
        if (!object) { result.error = L"字幕の追加に失敗しました。Undoで置換前の状態へ戻してください。"; return; }
        ++result.count;
        std::string text;
        for (char ch : c.text) { if (ch == '\\') text += '\\'; text += ch; }
        if (!section->set_object_item_value(object, L"テキスト", L"テキスト", text.c_str())) {
            result.error = L"字幕テキストの設定に失敗しました。Undoで戻してください。"; return;
        }
    }
}
static void collect_result() {
    DWORD code = 1;
    GetExitCodeProcess(job->process, &code);
    if (code != 0) { finish(L"文字起こしに失敗しました。「ログを開く」でworker.logを確認してください。"); return; }
    std::ifstream stream(job->folder / L"captions.tsv");
    if (!stream) { finish(L"文字起こし結果が見つかりません。ログを確認してください。"); return; }
    Insert result;
    std::string line;
    int previous = -1;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::istringstream row(line);
        Caption caption;
        char tab1, tab2;
        if (!(row >> caption.start) || !row.get(tab1) || tab1 != '\t' ||
            !(row >> caption.end) || !row.get(tab2) || tab2 != '\t' ||
            !std::getline(row, caption.text) || caption.text.empty() ||
            caption.start <= previous || caption.end < caption.start ||
            caption.end > job->end - job->info.select_range_start ||
            caption.text.find_first_of("\r\n\t\0", 0, 4) != std::string::npos) {
            finish(L"文字起こし結果の形式が不正です。字幕は追加していません。"); return;
        }
        previous = caption.end;
        result.captions.push_back(std::move(caption));
    }
    if (result.captions.empty()) { finish(L"選択範囲に発話が見つかりませんでした。"); return; }
    stream.close();
    const auto saved = save_caption_log();
    if (!editor->call_edit_section_param(&result, insert_captions)) {
        finish(L"編集中のため字幕を追加できません。" + saved); return;
    }
    if (!result.error.empty()) { finish(result.error + saved); return; }
    finish(std::to_wstring(result.count) + L"件の字幕をレイヤー " + std::to_wstring(result.layer + 1)
        + L" に追加しました（Undoで一括取消できます）。" + saved);
}
static void start() {
    if (job) return;
    if (editor->get_edit_state() != EDIT_HANDLE::EDIT_STATE_EDIT) {
        status(L"再生・出力を停止してから実行してください。"); return;
    }
    auto next = std::make_unique<Job>();
    editor->get_edit_info(&next->info, sizeof(next->info));
    if (next->info.select_range_start < 0 || next->info.select_range_end < next->info.select_range_start ||
        next->info.rate <= 0 || next->info.scale <= 0 || next->info.sample_rate <= 0) {
        status(L"タイムラインで開始・終了のフレーム範囲を選択してください。"); return;
    }
    next->info.select_range_end = std::min(next->info.select_range_end, next->info.frame_max);
    if (next->info.select_range_end < next->info.select_range_start) {
        status(L"選択範囲にオブジェクトがありません。"); return;
    }
    next->id = ++serial; next->revision = revision.load();
    next->next = next->info.select_range_start; next->end = next->info.select_range_end;
    next->model = control_text(model_box); next->device = control_text(device_box);
    next->hotwords = control_text(hotwords_box);
    auto style = selected_style();
    if (!style.empty()) next->style_alias = load_style(style);
    auto layer_text = control_text(layer_box);
    wchar_t* tail = nullptr;
    long requested_layer = wcstol(layer_text.c_str(), &tail, 10);
    if (layer_text.empty() || !tail || *tail || requested_layer < 0 || requested_layer > 10000) {
        status(L"出力レイヤーは0（自動）または1以上のレイヤー番号を入力してください。"); return;
    }
    next->target_layer = static_cast<int>(requested_layer) - 1;
    next->recover_speech = SendMessageW(recovery_box, BM_GETCHECK, 0, 0) == BST_CHECKED;
    auto ini = plugin_directory() / L"AviUtlSubtitler.ini";
    WritePrivateProfileStringW(L"Subtitler", L"hotwords", next->hotwords.c_str(), ini.c_str());

    if (next->model.empty()) { status(L"モデルを選択してください。"); return; }
    if (editor->call_read_section_param && !editor->call_read_section_param(next.get(), identify_media))
        next->media={};
    const auto temp = caption_logs::temporary_root();
    if (temp.empty()) { status(L"一時フォルダーを取得できません。"); return; }
    fs::create_directories(temp);
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const auto stamp = (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    next->folder = temp / (std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(stamp) + L"-" + std::to_wstring(serial));
    if (!fs::create_directory(next->folder)) { status(L"新しいログフォルダーを作れません。"); return; }
    _wfopen_s(&next->wav, (next->folder / L"audio.wav").c_str(), L"wb");
    if (!next->wav) { status(L"一時フォルダーに書き込めません。"); return; }
    wav_header(next->wav, next->info.sample_rate, 0);
    job = std::move(next);
    last_folder = job->folder;
    EnableWindow(run_button, FALSE); EnableWindow(cancel_button, TRUE);
    request_audio();
}
static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    try {
        if (message == AudioReady) {
            std::unique_ptr<AudioPacket> packet(reinterpret_cast<AudioPacket*>(lparam));
            if (!job || job->id != packet->id) return 0;
            if (packet->frame != job->next || packet->samples.empty() ||
                packet->samples.size() * 2ull + job->bytes > 0xffffffd0ull) {
                finish(L"音声を取得できないか範囲が長すぎます。短い範囲で再実行してください。"); return 0;
            }
            auto size = packet->samples.size();
            if (fwrite(packet->samples.data(), sizeof(int16_t), size, job->wav) != size) {
                finish(L"一時音声を書き込めません。空き容量を確認してください。"); return 0;
            }
            job->bytes += static_cast<uint32_t>(size * 2);
            if (job->next++ < job->end) request_audio();
            else if (unchanged()) launch_worker();
            else finish(L"編集内容が変わったため中止しました。");
            return 0;
        }
        if (message == WM_TIMER && wparam == 1 && job) {
            if (!unchanged()) finish(L"編集内容が変わったため中止しました。再実行してください。");
            else if (WaitForSingleObject(job->process, 0) == WAIT_OBJECT_0) collect_result();
            return 0;
        }
        if (message == WM_COMMAND) {
            switch (LOWORD(wparam)) {
            case 101: start(); break;
            case 102: finish(L"キャンセルしました。"); break;
            case 103: {
                const auto folder = log_folder();
                if (folder.empty()) status(L"文字起こしのログが見つかりません。");
                else if (reinterpret_cast<INT_PTR>(ShellExecuteW(window, L"open", folder.c_str(),
                    nullptr, nullptr, SW_SHOWNORMAL)) <= 32) status(L"ログフォルダーを開けません。");
                break;
            }
            case 104:
                if (HIWORD(wparam) == CBN_SELCHANGE) remember_style();
                break;
            case 105: choose_style(); break;
            case 106: save_style(); break;
            }
            return 0;
        }
        if (message == WM_SIZE && status_label) {
            MoveWindow(status_label, 12, 255, std::max(200, int(LOWORD(lparam)) - 24), 95, TRUE);
            MoveWindow(hotwords_box, 90, 76, std::max(180, int(LOWORD(lparam)) - 102), 25, TRUE);
        }
    } catch (const std::exception& error) {
        if (job) finish(utf8_to_wide(error.what()));
        else status(utf8_to_wide(error.what()));
        return 0;
    } catch (...) {
        finish(L"処理に失敗しました。一時フォルダーや設定を確認してください。");
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
extern "C" __declspec(dllexport) DWORD RequiredVersion() { return 2011100; }
extern "C" __declspec(dllexport) COMMON_PLUGIN_TABLE* GetCommonPluginTable() {
    static COMMON_PLUGIN_TABLE table{L"Subtitler 2", L"Subtitler 2.4.0"};
    return &table;
}
extern "C" __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host) {
    shutting_down.store(false, std::memory_order_release);
    editor = host->create_edit_handle();
    WNDCLASSEXW klass{}; klass.cbSize = sizeof(klass);
    klass.hInstance = instance; klass.lpfnWndProc = window_proc;
    klass.lpszClassName = L"AviUtlSubtitler.Panel";
    klass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&klass)) return;
    panel = CreateWindowExW(0, klass.lpszClassName, L"Subtitler 2", WS_POPUP,
        0, 0, 640, 365, nullptr, nullptr, instance, nullptr);
    if (!panel) return;
    auto control = [](LPCWSTR type, LPCWSTR text, DWORD style, int x, int y, int width, int height, int id) {
        HWND c = CreateWindowExW(0, type, text, WS_VISIBLE | WS_CHILD | style,
            x, y, width, height, panel, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return c;
    };

    control(L"STATIC", L"モデル", 0, 12, 45, 55, 22, 0);
    model_box = control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 70, 40, 160, 200, 0);
    for (auto text : {L"large-v3", L"medium", L"small", L"base", L"tiny"}) SendMessageW(model_box, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    SendMessageW(model_box, CB_SETCURSEL, 0, 0);
    control(L"STATIC", L"実行", 0, 250, 45, 45, 22, 0);
    device_box = control(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 300, 40, 100, 150, 0);
    for (auto text : {L"auto", L"cpu", L"cuda"}) SendMessageW(device_box, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    SendMessageW(device_box, CB_SETCURSEL, 0, 0);
    control(L"STATIC", L"用語ヒント", 0, 12, 80, 75, 22, 0);
    hotwords_box = control(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 90, 76, 510, 25, 0);
    SendMessageW(hotwords_box, EM_SETLIMITTEXT, 1000, 0);
    wchar_t hints[1024]{};
    auto ini = plugin_directory() / L"AviUtlSubtitler.ini";
    GetPrivateProfileStringW(L"Subtitler", L"hotwords", L"", hints, 1024, ini.c_str());
    SetWindowTextW(hotwords_box, hints);
    control(L"STATIC", L"出力レイヤー", 0, 12, 118, 90, 22, 0);
    layer_box = control(L"EDIT", L"0", WS_BORDER | ES_NUMBER, 110, 114, 55, 25, 0);
    control(L"STATIC", L"0: 前回の字幕用レイヤーを再利用", 0, 175, 118, 260, 22, 0);
    recovery_box = control(L"BUTTON", L"認識漏れ対策（無音判定なし）", BS_AUTOCHECKBOX, 12, 147, 290, 25, 0);
    control(L"STATIC", L"プリセット", 0, 12, 181, 75, 22, 0);
    style_box = control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 90, 176, 280, 240, 104);
    control(L"BUTTON", L"読込...", BS_PUSHBUTTON, 380, 176, 70, 28, 105);
    control(L"BUTTON", L"選択中から保存...", BS_PUSHBUTTON, 460, 176, 145, 28, 106);
    wchar_t saved_style[32768]{};
    GetPrivateProfileStringW(L"Subtitler", L"style", L"", saved_style, 32768, ini.c_str());
    refresh_styles(saved_style);
    run_button = control(L"BUTTON", L"選択範囲を文字起こし", BS_PUSHBUTTON, 12, 217, 200, 28, 101);
    cancel_button = control(L"BUTTON", L"キャンセル", BS_PUSHBUTTON, 225, 217, 100, 28, 102);
    control(L"BUTTON", L"ログを開く", BS_PUSHBUTTON, 340, 217, 110, 28, 103);
    EnableWindow(cancel_button, FALSE);
    status_label = control(L"STATIC", L"範囲を選んで文字起こしします。用語ヒントには人名や専門用語を入力できます。", 0, 12, 255, 610, 95, 0);
    host->register_window_client(L"Subtitler 2", panel);
    host->register_event_listener(EVENT_TYPE::UPDATE_OBJECT, nullptr, [](void*) { ++revision; });
    host->register_event_listener(EVENT_TYPE::CHANGE_EDIT_SCENE, nullptr, [](void*) { ++revision; });
    host->register_project_load_handler([](PROJECT_FILE*) { ++revision; });
}
extern "C" __declspec(dllexport) void UninitializePlugin() {
    shutting_down.store(true, std::memory_order_release);
    if (panel) {
        KillTimer(panel, 1);
        KillTimer(panel, 3);
        job.reset();
        // Host teardown has stopped the rendering/event services. Scheduling a
        // wait through EDIT_HANDLE here waits on a service that cannot answer,
        // even when this plugin has never submitted a rendering request.
        // Do not call back into the host from UninitializePlugin.
        MSG message;
        while (PeekMessageW(&message, panel, AudioReady, AudioReady, PM_REMOVE))
            delete reinterpret_cast<AudioPacket*>(message.lParam);
        DestroyWindow(panel); panel = nullptr;
        UnregisterClassW(L"AviUtlSubtitler.Panel", instance);
    }
    editor = nullptr;
}
BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { instance = module; DisableThreadLibraryCalls(module); }
    return TRUE;
}
extern "C" __declspec(dllexport) void InitializeConfig(CONFIG_HANDLE* config) {
    if (config && config->app_data_path) app_data_path = config->app_data_path;
}
