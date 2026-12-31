struct RecordReader {
    const u8* data;
    u32 left;

    template<class T>
    bool take(T& out) {
        if (left < sizeof(out)) return false;
        std::memcpy(&out, data, sizeof(out));
        data += sizeof(out);
        left -= sizeof(out);
        return true;
    }

    template<class T>
    bool array(u32 n, std::vector<T>& out) {
        const u64 bytes = u64(n) * sizeof(T);
        if (bytes > left) return false;
        out.resize(n);
        if (bytes) std::memcpy(out.data(), data, bytes);
        data += bytes;
        left -= bytes;
        return true;
    }

    template<class T>
    bool regions(u32 n, std::vector<T>& out) {
        return n && array(n, out) && !left;
    }
};
