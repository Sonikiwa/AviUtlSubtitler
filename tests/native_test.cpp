// Exercise the plugin against a mock SDK; no AviUtl project is modified.
#include "../native/Subtitler.cpp"
#include <cassert>
#include <iostream>

static EDIT_INFO mock_info{};
static EDIT_HANDLE* mock_handle;
static int created = 0;
static std::vector<int> positions;
static std::vector<std::string> texts;
static int collision_mode = 0;
static std::vector<OBJECT_HANDLE> deleted;
static int expected_layer = 5;
static std::string last_alias;
static void mock_insert_setup(EDIT_SECTION& section) {
    section.get_layer_name = [](int layer) -> LPCWSTR { return layer == 5 ? SubtitleLayerName : nullptr; };
    section.set_layer_name = [](int, LPCWSTR) {};
    section.count_object_effect = [](OBJECT_HANDLE, LPCWSTR) { return collision_mode == 3 ? 0 : 1; };
    section.delete_object = [](OBJECT_HANDLE object) { deleted.push_back(object); };
    section.get_layer_lock = [](int layer) { return layer == 3; };
    section.find_object = [](int layer, int cursor) -> OBJECT_HANDLE {
        if (layer == 4) return (void*)1;
        if (layer != 5 || !collision_mode) return nullptr;
        if (collision_mode == 2) return (void*)14;
        return cursor <= 129 ? (void*)11 : cursor <= 169 ? (void*)12 : (void*)13;
    };
    section.get_object_layer_frame = [](OBJECT_HANDLE object) {
        if (object == (void*)11) return OBJECT_LAYER_FRAME{5, 100, 129};
        if (object == (void*)12) return OBJECT_LAYER_FRAME{5, 140, 169};
        if (object == (void*)13) return OBJECT_LAYER_FRAME{5, 300, 329};
        if (object == (void*)14) return OBJECT_LAYER_FRAME{5, 90, 129};
        return OBJECT_LAYER_FRAME{4, 0, 999};
    };
    section.create_object_from_alias = [](LPCSTR alias, int layer, int frame, int length) -> OBJECT_HANDLE {
        last_alias = alias;
        assert(layer == expected_layer);
        assert(length == 30);
        assert(std::string(alias).find("effect.name=標準描画") != std::string::npos);
        positions.push_back(frame);
        return reinterpret_cast<void*>(static_cast<INT_PTR>(++created));
    };
    section.set_object_item_value = [](OBJECT_HANDLE, LPCWSTR, LPCWSTR, LPCSTR text) {
        texts.emplace_back(text); return true;
    };
}
int main() {
    auto styled = normalize_subtitle_style(
        "\xef\xbb\xbf[Object]\r\nlayer=9\r\nframe=100,299\r\ngroup=3\r\n"
        "[Object.0]\r\neffect.name=テキスト\r\nフォント=游ゴシック\r\nサイズ=72.00\r\n"
        "文字色=ffffff\r\nB=1\r\nテキスト=保存元の文章\\n二行目\r\nオブジェクトの長さを自動調節=1\r\n"
        "[Object.1]\r\neffect.name=標準描画\r\nX=12.00\r\nY=380.00\r\n"
        "[Object.2]\r\neffect.name=縁取り\r\nサイズ=4\r\n縁色=000000\r\n");
    assert(styled.find("フォント=游ゴシック") != std::string::npos);
    assert(styled.find("Y=380.00") != std::string::npos && styled.find("effect.name=縁取り") != std::string::npos);
    assert(styled.find("保存元の文章") == std::string::npos && styled.find("frame=") == std::string::npos);
    assert(styled.find("layer=") == std::string::npos && styled.find("group=") == std::string::npos);
    assert(styled.find("オブジェクトの長さを自動調節=0") != std::string::npos);
    assert(normalize_subtitle_style(styled) == styled);
    auto minimal = normalize_subtitle_style("[0]\nframe=10,20\n[0.0]\neffect.name=テキスト\nサイズ=60\n");
    assert(minimal.find("[Object.0]") != std::string::npos && minimal.find("effect.name=標準描画") != std::string::npos);
    for (const auto& invalid : {
        "[Object]\n[Object.0]\neffect.name=動画ファイル\n",
        "[0]\n[0.0]\neffect.name=テキスト\n[1]\n[1.0]\neffect.name=テキスト\n",
        "[Object]\nframe=1,5,10\n[Object.0]\neffect.name=テキスト\n"}) {
        bool failed = false;
        try { normalize_subtitle_style(invalid); } catch (const std::exception&) { failed = true; }
        assert(failed);
    }
    EDIT_HANDLE handle{};
    handle.get_edit_info = [](EDIT_INFO* result, int) { *result = mock_info; };
    editor = &handle;
    mock_info.scene_id = 7; mock_info.width = 1920; mock_info.height = 1080;
    mock_info.rate = 30000; mock_info.scale = 1001; mock_info.sample_rate = 48000;
    mock_info.layer_max = 5; mock_info.select_range_start = 100;
    job = std::make_unique<Job>(); job->info = mock_info; job->end = 200;
    job->revision = revision.load();
    EDIT_SECTION section{}; mock_insert_setup(section);
    Insert result{{{0, 29, "日本語"}, {40, 69, "声\\名前"}}};
    insert_captions(&result, &section);
    assert(result.count == 2 && result.layer == 5 && result.error.empty());
    assert((positions == std::vector<int>{100, 140}));
    assert(texts[0] == "日本語" && texts[1] == "声\\\\名前");
    job->style_alias = styled;
    Insert custom_style{{{0, 29, "認識した文章"}}};
    insert_captions(&custom_style, &section);
    assert(custom_style.count == 1 && custom_style.error.empty());
    assert(last_alias == styled && texts.back() == "認識した文章");
    job->style_alias.clear();
    collision_mode = 1;
    Insert replacement{{{0, 29, "再認識"}}};
    insert_captions(&replacement, &section);
    assert(replacement.layer == 5 && replacement.count == 1 && replacement.error.empty());
    assert((deleted == std::vector<OBJECT_HANDLE>{(void*)11, (void*)12}));
    deleted.clear();
    collision_mode = 2;
    Insert boundary{{{0, 29, "境界"}}};
    insert_captions(&boundary, &section);
    assert(boundary.count == 0 && !boundary.error.empty() && deleted.empty());
    collision_mode = 3;
    Insert protected_object{{{0, 29, "保護"}}};
    insert_captions(&protected_object, &section);
    assert(protected_object.count == 0 && !protected_object.error.empty() && deleted.empty());
    job->target_layer = 3;
    Insert locked{{{0, 29, "ロック"}}};
    insert_captions(&locked, &section);
    assert(locked.count == 0 && !locked.error.empty() && deleted.empty());
    job->target_layer = -1; collision_mode = 0;
    section.get_layer_name = [](int) -> LPCWSTR { return nullptr; };
    job->target_layer = 5;
    Insert explicit_layer{{{0, 29, "既存レイヤー"}}};
    insert_captions(&explicit_layer, &section);
    assert(explicit_layer.layer == 5 && explicit_layer.count == 1 && explicit_layer.error.empty());
    job->target_layer = -1; expected_layer = 0;
    Insert new_layer{{{0, 29, "初回"}}};
    insert_captions(&new_layer, &section);
    assert(new_layer.layer == 0 && new_layer.count == 1 && new_layer.error.empty());
    expected_layer = 5;
    ++revision;
    Insert stale{{{0, 29, "古い字幕"}}};
    insert_captions(&stale, &section);
    assert(stale.count == 0 && !stale.error.empty());
    job->revision = revision.load(); ++mock_info.scene_id;
    assert(!unchanged());
    assert(quote(L"C:\\space dir\\") == L"\"C:\\space dir\\\\\"");
    assert(quote(L"a\"b") == L"\"a\\\"b\"");
    FILE* file = tmpfile(); assert(file);
    wav_header(file, 48000, 100);
    assert(ftell(file) == 44);
    rewind(file); char header[44]{}; assert(fread(header, 1, 44, file) == 44);
    assert(std::string(header, 4) == "RIFF");
    uint32_t size; memcpy(&size, header + 40, 4); assert(size == 100);
    fclose(file);
    job.reset();
    // Full capture -> Unicode-path WAV -> Python process -> result collection,
    // using mock timeline audio. All controls remain hidden.
    mock_handle = &handle;
    handle.get_edit_state = []() { return EDIT_HANDLE::EDIT_STATE_EDIT; };
    handle.wait_rendering_task = []() {};
    handle.rendering_scene_audio = [](int frame, void* param,
        void (*callback)(void*, int, const float*, const float*, int)) {
        int64_t rate = mock_info.sample_rate * int64_t(mock_info.scale);
        int samples = int((frame + 1) * rate / mock_info.rate - frame * rate / mock_info.rate);
        std::vector<float> silence(samples, 0.f);
        callback(param, frame, silence.data(), silence.data(), samples);
        return true;
    };
    HOST_APP_TABLE host{};
    host.create_edit_handle = []() { return mock_handle; };
    host.register_window_client = [](LPCWSTR, HWND) {};
    host.register_event_listener = [](EVENT_TYPE, void*, void (*)(void*)) {};
    host.register_project_load_handler = [](void (*)(PROJECT_FILE*)) {};
    instance = GetModuleHandleW(nullptr);
    RegisterPlugin(&host);
    assert(panel && status_label);
    auto root = fs::current_path();
    auto test_data = root / L"dist/style-test-data";
    fs::create_directories(test_data / L"Alias/AviUtlSubtitler");
    auto test_data_string = test_data.wstring();
    CONFIG_HANDLE config{}; config.app_data_path = test_data_string.c_str();
    InitializeConfig(&config);
    assert(style_directory() == test_data / L"Alias/AviUtlSubtitler");
    auto style_path = style_directory() / L"実況字幕.object";
    { std::ofstream file(style_path, std::ios::binary); file << styled; }
    assert(load_style(style_path) == styled);
    refresh_styles(style_path);
    assert(selected_style() == style_path);
    remember_style();
    wchar_t persisted_style[32768]{};
    GetPrivateProfileStringW(L"Subtitler", L"style", L"", persisted_style, 32768,
        (plugin_directory() / L"AviUtlSubtitler.ini").c_str());
    assert(fs::path(persisted_style) == style_path);
    auto ini = plugin_directory() / L"AviUtlSubtitler.ini";
    WritePrivateProfileStringW(L"Subtitler", L"python",
        (root / L".venv/Scripts/python.exe").c_str(), ini.c_str());
    WritePrivateProfileStringW(L"Subtitler", L"worker",
        (root / L"bridge_worker.py").c_str(), ini.c_str());
    mock_info.select_range_start = 100; mock_info.select_range_end = 102;
    mock_info.frame_max = 200;
    SetWindowTextW(hotwords_box, L"ガチアサリ、声\\名前");
    SendMessageW(recovery_box, BM_SETCHECK, BST_CHECKED, 0);
    start(); assert(job);
    assert(job->hotwords == L"ガチアサリ、声\\名前");
    assert(job->recover_speech && job->target_layer == -1);
    assert(job->style_alias == styled);
    auto started = GetTickCount64();
    while (job && GetTickCount64() - started < 15000) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message); DispatchMessageW(&message);
        }
        Sleep(10);
    }
    assert(!job);
    assert(control_text(status_label) == L"選択範囲に発話が見つかりませんでした。");
    std::ifstream wav(last_folder / L"audio.wav", std::ios::binary);
    wav.read(header, 44); memcpy(&size, header + 40, 4);
    assert(size == uint32_t((103ll * 48000 * 1001 / 30000 - 100ll * 48000 * 1001 / 30000) * 2));
    assert(fs::is_regular_file(last_folder / L"captions.tsv"));
    start(); assert(job);
    finish(L"cancelled");
    MSG message;
    while (PeekMessageW(&message, panel, AudioReady, AudioReady, PM_REMOVE)) DispatchMessageW(&message);
    assert(!job && control_text(status_label) == L"cancelled");
    auto invalid_style = style_directory() / L"不正.object";
    { std::ofstream file(invalid_style, std::ios::binary); file << "[Object]\n[Object.0]\neffect.name=動画ファイル\n"; }
    refresh_styles(invalid_style);
    SendMessageW(panel, WM_COMMAND, 101, 0);
    assert(!job && control_text(status_label) == L"テキストオブジェクト1個を選択してください。");
    refresh_styles(); SendMessageW(style_box, CB_SETCURSEL, 0, 0); remember_style();
    // Shutdown must not reenter the host rendering queue: the real host has
    // already stopped servicing it and even an idle wait deadlocks.
    handle.wait_rendering_task = []() { assert(false && "Host call during teardown"); };
    PostMessageW(panel, AudioReady, 0, reinterpret_cast<LPARAM>(new AudioPacket{}));
    UninitializePlugin();
    assert(!panel && !editor && shutting_down.load());
    // Late completion is discarded without posting into the destroyed UI.
    audio_callback(new RenderContext{nullptr, 999}, 0, nullptr, nullptr, 0);
    UninitializePlugin();
    std::cout << "Native tests passed: offsets, layers, stale edits, quoting, WAV, capture/worker integration, cancel\n";
}
