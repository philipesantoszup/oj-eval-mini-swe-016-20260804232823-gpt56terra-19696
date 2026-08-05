#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace std;

constexpr int ORDER = 40;
constexpr int MAGIC = 0x42505431;

struct Key {
    char name[65];
    int32_t value;
};
struct Entry {
    Key key;
    uint8_t alive;
    uint8_t pad[3];
};
struct Node {
    uint8_t leaf;
    uint16_t count;
    uint32_t next;
    Entry entries[ORDER];
    Key separators[ORDER];
    uint32_t child[ORDER + 1];
};
struct Header {
    int32_t magic;
    uint32_t root;
    uint32_t pages;
};

static_assert(sizeof(Node) < 8192, "page is unexpectedly large");

int cmpKey(const Key &a, const Key &b) {
    int x = strcmp(a.name, b.name);
    if (x) return x;
    return (a.value > b.value) - (a.value < b.value);
}
Key makeKey(const string &s, int v) {
    Key k{};
    memcpy(k.name, s.c_str(), min(s.size(), sizeof(k.name) - 1));
    k.value = v;
    return k;
}

class BPlusTree {
    fstream file;
    Header h{};
    streamoff offset(uint32_t id) const { return sizeof(Header) + streamoff(id - 1) * sizeof(Node); }
    Node read(uint32_t id) {
        Node n{};
        file.clear(); file.seekg(offset(id)); file.read(reinterpret_cast<char*>(&n), sizeof(n));
        return n;
    }
    void write(uint32_t id, const Node &n) {
        file.clear(); file.seekp(offset(id)); file.write(reinterpret_cast<const char*>(&n), sizeof(n)); file.flush();
    }
    void writeHeader() {
        file.clear(); file.seekp(0); file.write(reinterpret_cast<const char*>(&h), sizeof(h)); file.flush();
    }
    uint32_t allocate(const Node &n) {
        uint32_t id = h.pages++;
        write(id, n);
        writeHeader();
        return id;
    }
    uint32_t descend(const Key &k) {
        uint32_t id = h.root;
        while (true) {
            Node n = read(id);
            if (n.leaf) return id;
            int i = 0;
            while (i < n.count && cmpKey(n.separators[i], k) <= 0) ++i;
            id = n.child[i];
        }
    }
    Key firstKey(uint32_t id) {
        Node n = read(id);
        while (!n.leaf) { id = n.child[0]; n = read(id); }
        return n.entries[0].key;
    }
    void insertIntoParent(vector<uint32_t> path, uint32_t left, const Key &sep, uint32_t right) {
        if (path.empty()) {
            Node root{};
            root.leaf = 0; root.count = 1; root.separators[0] = sep;
            root.child[0] = left; root.child[1] = right;
            h.root = allocate(root); writeHeader();
            return;
        }
        uint32_t id = path.back(); path.pop_back();
        Node n = read(id);
        int pos = 0; while (pos <= n.count && n.child[pos] != left) ++pos;
        // The path is generated from current pointers, so this is always found.
        for (int i = n.count; i > pos; --i) n.separators[i] = n.separators[i - 1];
        for (int i = n.count + 1; i > pos + 1; --i) n.child[i] = n.child[i - 1];
        n.separators[pos] = sep; n.child[pos + 1] = right; ++n.count;
        if (n.count < ORDER) { write(id, n); return; }

        int total = n.count, mid = total / 2;
        Key promote = n.separators[mid];
        Node r{};
        r.leaf = 0;
        r.count = total - mid - 1;
        for (int i = 0; i < r.count; ++i) r.separators[i] = n.separators[mid + 1 + i];
        for (int i = 0; i <= r.count; ++i) r.child[i] = n.child[mid + 1 + i];
        n.count = mid;
        uint32_t rid = allocate(r);
        write(id, n);
        insertIntoParent(path, id, promote, rid);
    }
public:
    BPlusTree() {
        file.open("database.dat", ios::in | ios::out | ios::binary);
        if (!file) {
            file.clear();
            file.open("database.dat", ios::out | ios::binary); file.close();
            file.open("database.dat", ios::in | ios::out | ios::binary);
        }
        file.seekg(0); file.read(reinterpret_cast<char*>(&h), sizeof(h));
        if (!file || h.magic != MAGIC || h.root == 0) {
            file.clear();
            h = {MAGIC, 1, 2};
            Node root{}; root.leaf = 1;
            writeHeader(); write(1, root);
        }
    }
    void insert(const string &s, int v) {
        Key k = makeKey(s, v);
        vector<uint32_t> path;
        uint32_t id = h.root;
        while (true) {
            Node n = read(id);
            if (n.leaf) break;
            path.push_back(id);
            int i = 0; while (i < n.count && cmpKey(n.separators[i], k) <= 0) ++i;
            id = n.child[i];
        }
        Node leaf = read(id);
        int p = 0; while (p < leaf.count && cmpKey(leaf.entries[p].key, k) < 0) ++p;
        if (p < leaf.count && cmpKey(leaf.entries[p].key, k) == 0) {
            leaf.entries[p].alive = 1; write(id, leaf); return;
        }
        for (int i = leaf.count; i > p; --i) leaf.entries[i] = leaf.entries[i - 1];
        leaf.entries[p] = {k, 1, {0,0,0}}; ++leaf.count;
        if (leaf.count < ORDER) { write(id, leaf); return; }
        int mid = leaf.count / 2;
        Node right{}; right.leaf = 1; right.count = leaf.count - mid; right.next = leaf.next;
        for (int i = 0; i < right.count; ++i) right.entries[i] = leaf.entries[mid + i];
        leaf.count = mid;
        uint32_t rid = allocate(right);
        leaf.next = rid; write(id, leaf);
        insertIntoParent(path, id, right.entries[0].key, rid);
    }
    void erase(const string &s, int v) {
        Key k = makeKey(s, v);
        uint32_t id = descend(k);
        // A stale separator can direct to the preceding leaf; linked-leaf scan is safe.
        while (id) {
            Node n = read(id);
            for (int i = 0; i < n.count; ++i) {
                int c = cmpKey(n.entries[i].key, k);
                if (c == 0) { n.entries[i].alive = 0; write(id, n); return; }
                if (c > 0) return;
            }
            id = n.next;
        }
    }
    void find(const string &s) {
        Key low = makeKey(s, numeric_limits<int>::min());
        uint32_t id = descend(low);
        bool any = false;
        while (id) {
            Node n = read(id);
            for (int i = 0; i < n.count; ++i) {
                int c = strcmp(n.entries[i].key.name, s.c_str());
                if (c < 0) continue;
                if (c > 0) { cout << (any ? "\n" : "null\n"); return; }
                if (n.entries[i].alive) {
                    if (any) cout << ' ';
                    cout << n.entries[i].key.value; any = true;
                }
            }
            id = n.next;
        }
        cout << (any ? "\n" : "null\n");
    }
};

int main() {
    ios::sync_with_stdio(false);
    cin.tie(nullptr);
    BPlusTree tree;
    int n;
    if (!(cin >> n)) return 0;
    string op, index;
    int value;
    while (n--) {
        cin >> op >> index;
        if (op == "find") tree.find(index);
        else {
            cin >> value;
            if (op == "insert") tree.insert(index, value);
            else tree.erase(index, value);
        }
    }
}
