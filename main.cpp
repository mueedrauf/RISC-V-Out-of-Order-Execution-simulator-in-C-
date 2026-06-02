#include <iostream>
#include <fstream>
#include <vector>
#include <queue>
#include <string>
#include <map>
using namespace std;

enum class Opcode { ADD, SUB, MUL, ADDI, LW, SW, INVALID };
enum class InstState { IN_POOL, IN_ISSUE_QUEUE, EXECUTING, COMPLETED, RETIRED };

struct Instruction {
    int id, imm, latency, remainingCycles, result;
    int memoryAddress, storeValue, robIndex;
    int rdArch, rs1Arch, rs2Arch;
    int rdPhys, rs1Phys, rs2Phys, oldPhys;
    Opcode opcode;
    InstState state;
    string rd, rs1, rs2, originalText;
};

struct ROBEntry {
    int robIndex, destinationArch, destinationPhys, oldPhys, value, memoryAddress, storeValue;
    bool ready, retired;
    Instruction inst;
};

class ArchRegFile {
    int regs[32] = {};
public:
    void write(int r, int v) { if (r > 0 && r < 32) regs[r] = v; }
    int  read(int r)         { return (r >= 0 && r < 32) ? regs[r] : 0; }
    void print() {
        cout << "\nCommitted Architectural Register File:\n";
        for (int i = 0; i < 32; i++) {
            cout << "x" << i << "=" << regs[i];
            cout << ((i+1)%4==0 ? "\n" : "\t\t");
        }
    }
};

class PhysRegFile {
    vector<int>  vals;
    vector<bool> rdy;
public:
    PhysRegFile(int n = 64) : vals(n, 0), rdy(n, true) {}
    int  size()              { return vals.size(); }
    int  read(int p)         { return (p >= 0 && p < (int)vals.size()) ? vals[p] : 0; }
    bool isReady(int p)      { return (p < 0 || p >= (int)rdy.size()) ? true : rdy[p]; }
    void markBusy(int p)     { if (p > 0 && p < (int)rdy.size()) rdy[p] = false; }
    void write(int p, int v) {
        if (p > 0 && p < (int)vals.size()) { vals[p] = v; rdy[p] = true; }
    }
    void print() {
        cout << endl<< "Physical Register File: "<<endl;
        for (int i = 0; i < 40; i++) {
            cout << "p" << i << "=" << vals[i] << "(" << (rdy[i]?"R":"B") << ")";
            cout << ((i+1)%4==0 ? "\n" : "\t\t");
        }
        cout << "R=Ready B=Busy"<<endl;
    }
};

class RAT {
    int table[32];
public:
    RAT() { for (int i = 0; i < 32; i++) table[i] = i; }
    int  get(int a)         { return (a >= 0 && a < 32) ? table[a] : -1; }
    void set(int a, int p)  { if (a > 0 && a < 32) table[a] = p; }
    void print() {
        cout << endl << "RAT:"<< endl;
        for (int i = 0; i < 32; i++) {
            cout << "x" << i << "->p" << table[i];
            cout << ((i+1)%4==0 ? "\n" : "\t\t");
        }
    }
};

class DataMemory {
    map<int,int> mem;
public:
    int  load(int addr)          { return mem.count(addr) ? mem[addr] : 0; }
    void store(int addr, int v)  { mem[addr] = v; }
    void print() {
        cout << endl << "Data Memory: "<< endl;
        if (mem.empty()) { cout << "empty"<<endl; return; }
        for (auto& [addr, val] : mem) cout << "mem[" << addr << "]=" << val << endl;
    }
};

// ── Parser ────────────────────────────────────────────────────────────────────

static int regIdx(const string& s) {
    if (s.size() < 2 || s[0] != 'x') return -1;
    int idx = stoi(s.substr(1));
    return (idx >= 0 && idx <= 31) ? idx : -1;
}

static int latencyOf(Opcode op) {
    if (op == Opcode::MUL) return 3;
    if (op == Opcode::LW || op == Opcode::SW) return 2;
    return 1;
}

static Opcode parseOp(const string& s) {
    if (s=="add")  return Opcode::ADD;
    if (s=="sub")  return Opcode::SUB;
    if (s=="mul")  return Opcode::MUL;
    if (s=="addi") return Opcode::ADDI;
    if (s=="lw")   return Opcode::LW;
    if (s=="sw")   return Opcode::SW;
    return Opcode::INVALID;
}

static string cleanLine(string s) {
    auto c = s.find('#');
    if (c != string::npos) s = s.substr(0, c);
    for (char& ch : s) if (ch==',' || ch=='(' || ch==')') ch = ' ';
    size_t start = s.find_first_not_of(' ');
    return start == string::npos ? "" : s.substr(start);
}

static vector<Instruction> parseFile(const string& filename) {
    ifstream f(filename);
    if (!f) { cerr << "Cannot open: " << filename << "\n"; exit(1); }

    vector<Instruction> out;
    string line;
    int id = 1;

    while (getline(f, line)) {
        line = cleanLine(line);
        if (line.empty()) continue;

        string tok;
        string tokens[5];
        int tc = 0;
        for (size_t i = 0; i <= line.size(); i++) {
            char ch = (i < line.size()) ? line[i] : ' ';
            if (ch == ' ') {
                if (!tok.empty() && tc < 5) { tokens[tc++] = tok; tok.clear(); }
            } else tok += ch;
        }

        Instruction inst{};
        inst.id = id++;
        inst.opcode = parseOp(tokens[0]);
        inst.latency = latencyOf(inst.opcode);
        inst.remainingCycles = inst.latency;
        inst.state = InstState::IN_POOL;
        inst.robIndex = inst.rdArch = inst.rs1Arch = inst.rs2Arch = -1;
        inst.rdPhys = inst.rs1Phys = inst.rs2Phys = inst.oldPhys = -1;
        inst.originalText = line;

        Opcode op = inst.opcode;
        if (op==Opcode::ADD || op==Opcode::SUB || op==Opcode::MUL) {
            inst.rd=tokens[1]; inst.rs1=tokens[2]; inst.rs2=tokens[3];
            inst.rdArch=regIdx(inst.rd); inst.rs1Arch=regIdx(inst.rs1); inst.rs2Arch=regIdx(inst.rs2);
        } else if (op==Opcode::ADDI) {
            inst.rd=tokens[1]; inst.rs1=tokens[2]; inst.imm=stoi(tokens[3]);
            inst.rdArch=regIdx(inst.rd); inst.rs1Arch=regIdx(inst.rs1);
        } else if (op==Opcode::LW) {
            inst.rd=tokens[1]; inst.imm=stoi(tokens[2]); inst.rs1=tokens[3];
            inst.rdArch=regIdx(inst.rd); inst.rs1Arch=regIdx(inst.rs1);
        } else if (op==Opcode::SW) {
            inst.rs2=tokens[1]; inst.imm=stoi(tokens[2]); inst.rs1=tokens[3];
            inst.rs1Arch=regIdx(inst.rs1); inst.rs2Arch=regIdx(inst.rs2);
        } else {
            cerr << "Invalid: " << line << "\n"; continue;
        }
        out.push_back(inst);
    }
    return out;
}

// ── Simulator ─────────────────────────────────────────────────────────────────

class Simulator {
    vector<Instruction> pool, issueQ, execQ;
    vector<ROBEntry>    rob;
    ArchRegFile  archRF;
    PhysRegFile  physRF;
    RAT          rat;
    DataMemory   dmem;
    queue<int>   freeList;

    int cycle=1, nextROB=0, retired=0, total;
    int stallCnt=0, memStallCnt=0, oooCount=0;
    static const int IQ_MAX=8, EQ_MAX=3, IW=2;

    bool hasDest(const Instruction& i) { return i.opcode!=Opcode::SW && i.rdArch>0; }

    bool operandsReady(const Instruction& i) {
        if (!physRF.isReady(i.rs1Phys)) return false;
        if (i.rs2Phys != -1 && !physRF.isReady(i.rs2Phys)) return false;
        return true;
    }

    bool olderStoreExists(const Instruction& i) {       // to detect load sord hazards
        if (i.opcode != Opcode::LW) return false;       // if instruction is not a load ignore this check
        for (auto& e : rob) {
            if (e.retired) continue;
            if (e.robIndex >= i.robIndex) break;            // break if we have an older re order buffer entry
            if (e.inst.opcode == Opcode::SW) return true;   //store older than load then hazard exist
        }
        return false;
    }

    int robPos(int idx) {       //updating the ROB entry after execution
        for (int i = 0; i < (int)rob.size(); i++) if (rob[i].robIndex==idx) return i;
        return -1;
    }

    int execOp(const Instruction& i) {
        int a = physRF.read(i.rs1Phys);
        int b = (i.rs2Phys != -1) ? physRF.read(i.rs2Phys) : 0;
        if (i.opcode==Opcode::ADD)  return a+b;
        if (i.opcode==Opcode::SUB)  return a-b;
        if (i.opcode==Opcode::MUL)  return a*b;
        if (i.opcode==Opcode::ADDI) return a+i.imm;
        if (i.opcode==Opcode::LW)   return dmem.load(a+i.imm);
        return 0;
    }

    void printI(const Instruction& i) { cout << "I" << i.id << ": " << i.originalText; }

    void printState() {
        cout << endl<< "========================================"<< endl;
        cout << "Cycle: " << cycle << endl;
        cout << "========================================"<<endl;

        cout << endl << "Instruction Pool:" << endl;
        if (pool.empty()) cout << "empty" << endl;
        else for (auto& i : pool) { printI(i); cout << endl; }

        cout << endl << "Issue Queue:"<< endl;
        if (issueQ.empty()) cout << "empty"<< endl;
        else for (auto& i : issueQ) {
            printI(i);
            cout << " | ROB" << i.robIndex << " | rs1:p" << i.rs1Phys;
            if (i.rs2Phys!=-1) cout << " rs2:p" << i.rs2Phys;
            if (hasDest(i))    cout << " rd:p" << i.rdPhys;
            if (!operandsReady(i))     cout << " | stalled: waiting for physical operand";
            else if (olderStoreExists(i)) cout << " | stalled: waiting for older store to retire";
            else                       cout << " | ready";
            cout << "\n";
        }

        cout << "\nExecute Queue:\n";
        if (execQ.empty()) cout << "empty\n";
        else for (auto& i : execQ) {
            printI(i);
            cout << " | ROB" << i.robIndex;
            if (hasDest(i)) cout << " | rd:p" << i.rdPhys;
            cout << " | remaining cycles: " << i.remainingCycles << "\n";
        }

        cout << "\nROB / Retire Queue:\n";
        bool any = false;
        for (auto& e : rob) if (!e.retired) { any=true; break; }
        if (!any) cout << "empty\n";
        else for (auto& e : rob) {
            if (e.retired) continue;
            cout << "ROB" << e.robIndex << " | ";
            printI(e.inst);
            if (e.inst.opcode==Opcode::SW)
                cout << " | STORE | address: " << e.memoryAddress << " | value: " << e.storeValue;
            else
                cout << " | x" << e.destinationArch << "->p" << e.destinationPhys << " | old p" << e.oldPhys;
            cout << (e.ready ? " | ready" : " | not ready");
            if (e.ready && e.inst.opcode!=Opcode::SW) cout << " | value: " << e.value;
            cout << "\n";
        }

        archRF.print();
        rat.print();
        physRF.print();

        cout << "\nFree List: ";
        auto tmp = freeList; int n=0;
        while (!tmp.empty() && n<20) { cout << "p" << tmp.front() << " "; tmp.pop(); n++; }
        if (!tmp.empty()) cout << "...";
        cout << "\n";

        dmem.print();
        cout << "========================================\n";
    }

    void dispatch() {
        while (!pool.empty() &&
               (int)issueQ.size() < IQ_MAX &&
               (!hasDest(pool.front()) || !freeList.empty())) {

            Instruction i = pool.front(); pool.erase(pool.begin());
            i.state = InstState::IN_ISSUE_QUEUE;
            i.robIndex = nextROB;
            i.rs1Phys = rat.get(i.rs1Arch);
            i.rs2Phys = (i.rs2Arch != -1) ? rat.get(i.rs2Arch) : -1;

            if (hasDest(i)) {
                i.oldPhys = rat.get(i.rdArch);
                i.rdPhys  = freeList.front(); freeList.pop();
                rat.set(i.rdArch, i.rdPhys);
                physRF.markBusy(i.rdPhys);
            }

            ROBEntry e{};
            e.robIndex=nextROB; e.inst=i;
            e.destinationArch=i.rdArch; e.destinationPhys=i.rdPhys; e.oldPhys=i.oldPhys;

            rob.push_back(e);
            issueQ.push_back(i);

            cout << "\nDispatched: "; printI(i); cout << " | ROB" << i.robIndex;
            if (hasDest(i))
                cout << " | x" << i.rdArch << " p" << i.oldPhys << "->p" << i.rdPhys;
            else
                cout << " | store, no rename";
            cout << "\n";
            nextROB++;
        }
    }

   void issue() {
    int issued = 0;
    vector<Instruction> remain;

    for (size_t i = 0; i < issueQ.size(); i++) {
        auto inst = issueQ[i];

        if (issued < IW &&
            (int)execQ.size() < EQ_MAX &&
            operandsReady(inst) &&
            !olderStoreExists(inst)) {

            inst.state = InstState::EXECUTING;
            inst.remainingCycles = inst.latency;
            execQ.push_back(inst);
            issued++;

            if (i != 0) {
                oooCount++;
                cout << "\nOut-of-order issue: ";
                printI(inst);
                cout << " issued before older stalled instruction(s)." << endl;
            }

        } else {
            remain.push_back(inst);

            if (!operandsReady(inst)) stallCnt++;

            if (inst.opcode == Opcode::LW && olderStoreExists(inst)) {
                memStallCnt++;
                cout << "\nMemory-order stall: ";
                printI(inst);
                cout << " waits because an older store has not retired yet." << endl;
            }
        }
    }

    issueQ = remain;
}
    void execute() {
        vector<Instruction> still;
        for (auto inst : execQ) {
            inst.remainingCycles--;
            if (inst.remainingCycles > 0) { still.push_back(inst); continue; }

            inst.state = InstState::COMPLETED;
            if (inst.opcode == Opcode::SW) {
                int addr = physRF.read(inst.rs1Phys) + inst.imm;
                int val  = physRF.read(inst.rs2Phys);
                int p = robPos(inst.robIndex);
                rob[p].memoryAddress=addr; rob[p].storeValue=val; rob[p].ready=true;
                cout << "Completed STORE "; printI(inst);
                cout << " | addr " << addr << " val " << val << " | ROB" << inst.robIndex << " ready\n";
            } else {
                inst.result = execOp(inst);
                if (hasDest(inst) && inst.rdPhys >= 0) {
                    physRF.write(inst.rdPhys, inst.result);
                }
                int p = robPos(inst.robIndex);
                rob[p].value=inst.result; rob[p].ready=true;
                cout << "\nCompleted "; printI(inst);
                if (inst.opcode==Opcode::LW)
                    cout << " | loaded from addr " << physRF.read(inst.rs1Phys)+inst.imm;
                cout << " | value " << inst.result;
                if (hasDest(inst)) cout << " -> p" << inst.rdPhys;
                cout << " | ROB" << inst.robIndex << " ready\n";
            }
        }
        execQ = still;
    }

    void retire() {
        for (auto& e : rob) {
            if (e.retired) continue;
            if (!e.ready) {
                cout << "\nROB head not ready. Stalled at ROB" << e.robIndex << ".\n";
                break;
            }
            if (e.inst.opcode == Opcode::SW) {
                dmem.store(e.memoryAddress, e.storeValue);
                cout << "\nRetired STORE ROB" << e.robIndex << " | ";
                printI(e.inst);
                cout << " | mem[" << e.memoryAddress << "]=" << e.storeValue << "\n";
            } else if (e.destinationArch > 0) {
                archRF.write(e.destinationArch, e.value);
                if (e.oldPhys > 0) freeList.push(e.oldPhys);
                cout << "\nRetired ROB" << e.robIndex << " | ";
                printI(e.inst);
                cout << " | x" << e.destinationArch << "=" << e.value
                     << " | freed p" << e.oldPhys << "\n";
            }
            e.retired = true;
            retired++;
            break;
        }
    }

public:
    Simulator(const vector<Instruction>& prog) : physRF(64), total(prog.size()) {
        pool = prog;
        for (int i = 32; i < physRF.size(); i++) freeList.push(i);
    }

    void run() {
        cout << "\nRISC-V Out-of-Order Simulator Started\n";
        while (retired < total) {
            printState();
            retire(); execute(); issue(); dispatch();
            cycle++;
        }
        printState();
        cout << "\nSimulation Finished.\n";
        cout << "Total cycles: "           << cycle-1    << "\n";
        cout << "Instructions retired: "   << retired    << "\n";
        cout << "Operand stalls: "         << stallCnt   << "\n";
        cout << "Memory-order stalls: "    << memStallCnt<< "\n";
        cout << "Out-of-order issues: "    << oooCount   << "\n";
        cout << "IPC: " << (cycle>1 ? (double)retired/(cycle-1) : 0.0) << "\n";
    }
};

int main() {
    auto prog = parseFile("program.asm");
    Simulator sim(prog);
    sim.run();
}