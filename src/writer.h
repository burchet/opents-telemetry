#pragma once

// Compresses recordings and limits their folder.

constexpr uintmax_t FOLDER_LIMIT = 500 * 1024 * 1024;

std::atomic<long long> recorded_bytes{0};

// Matches names like 20260131-235959_MAP.jsonl.gz only.
bool is_recording(const std::wstring &name) {
    if (name.size() < 22 || name[8] != L'-' || name[15] != L'_') return false;
    for (int i = 0; i < 15; i++)
        if (i != 8 && !iswdigit(name[i])) return false;
    return name.ends_with(L".jsonl") || name.ends_with(L".jsonl.gz");
}

// Deletes the oldest recordings beyond the limit.
void trim_folder(const std::filesystem::path &folder, uintmax_t limit) {
    std::error_code error;
    std::vector<std::filesystem::path> found;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        if (is_recording(it->path().filename().wstring())) found.push_back(it->path());
    // Names start with the time, newest first.
    std::sort(found.rbegin(), found.rend());
    uintmax_t total = 0;
    for (size_t i = 0; i < found.size(); i++) {
        uintmax_t size = std::filesystem::file_size(found[i], error);
        if (!error) total += size;
        // The newest one always stays.
        if (i && total > limit) std::filesystem::remove(found[i], error);
    }
}

// Writes lines away from the game thread.
class FileWriter {
public:
    void open_file(const std::wstring &path) {
        std::lock_guard guard(lock);
        next_path = path;
        lines.clear();
        ending = false;
        recorded_bytes = 0;
        if (!running) std::thread(&FileWriter::run, this).detach();
        running = true;
        ready.notify_one();
    }
    void add_line(std::string line) {
        std::lock_guard guard(lock);
        lines.push_back(std::move(line));
        ready.notify_one();
    }
    void end_file() {
        std::lock_guard guard(lock);
        ending = true;
        ready.notify_one();
    }

private:
    void run() {
        for (;;) {
            std::unique_lock guard(lock);
            ready.wait(guard, [this] { return !lines.empty() || !next_path.empty() || ending; });
            std::wstring path = std::exchange(next_path, {});
            std::deque<std::string> batch = std::exchange(lines, {});
            bool last = std::exchange(ending, false);
            guard.unlock();
            if (!path.empty()) start_file(path);
            if (!file) continue;
            std::string text;
            for (const std::string &line : batch) (text += line) += '\n';
            // Flushing keeps the file readable after crashes.
            if (!text.empty()) write_text(text, Z_SYNC_FLUSH);
            if (last) close_file();
        }
    }
    void start_file(const std::wstring &path) {
        close_file();
        trim_folder(std::filesystem::path(path).parent_path(), FOLDER_LIMIT);
        stream = {};
        // Adding 16 selects the gzip format.
        if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) return;
        file = _wfopen(path.c_str(), L"wb");
        if (!file) deflateEnd(&stream);
    }
    void write_text(const std::string &text, int flush) {
        unsigned char out[1 << 16];
        stream.next_in = (Bytef *)text.data();
        stream.avail_in = (uInt)text.size();
        do {
            stream.next_out = out;
            stream.avail_out = sizeof out;
            deflate(&stream, flush);
            size_t size = sizeof out - stream.avail_out;
            fwrite(out, 1, size, file);
            recorded_bytes += size;
        } while (!stream.avail_out);
        fflush(file);
    }
    void close_file() {
        if (!file) return;
        write_text({}, Z_FINISH);
        deflateEnd(&stream);
        fclose(file);
        file = nullptr;
    }
    std::mutex lock;
    std::condition_variable ready;
    std::deque<std::string> lines;
    std::wstring next_path;
    bool running = false, ending = false;
    // Only the writer thread uses these.
    FILE *file = nullptr;
    z_stream stream{};
};

// Never destroyed, its thread runs on.
FileWriter &file_writer() {
    static FileWriter *writer = new FileWriter;
    return *writer;
}
