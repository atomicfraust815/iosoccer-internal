#pragma once
#include <cstdint>
#include <cstring>
#include <Windows.h>

class VMT_Hook {
    
    uintptr_t** m_instance = nullptr;
    uintptr_t* m_originalVMT = nullptr;
    uintptr_t* m_newVMT = nullptr;
    size_t m_vmtSize = 0;

    
    uintptr_t* m_vtable = nullptr;   
    size_t m_hookedIndex = 0;        // slot parcheado
    uintptr_t m_originalSlot = 0;    
    bool m_inPlace = false;

public:
    VMT_Hook() = default;
    ~VMT_Hook() { Unhook(); }

    
    bool Create(void* inst, size_t vmtSize = 64) {
        if (!inst || vmtSize == 0) return false;

        Unhook();

        m_instance = (uintptr_t**)inst;
        m_originalVMT = *m_instance;
        if (!m_originalVMT) {
            m_instance = nullptr;
            return false;
        }

        m_vmtSize = vmtSize;

        m_newVMT = new uintptr_t[m_vmtSize];
        std::memcpy(m_newVMT, m_originalVMT, m_vmtSize * sizeof(uintptr_t));
        *m_instance = m_newVMT;
        m_inPlace = false;
        return true;
    }

    
    
    bool CreateFromVTable(uintptr_t* vtable) {
        if (!vtable) return false;
        Unhook();
        m_vtable = vtable;
        m_inPlace = true;
        return true;
    }

    template<typename T>
    T Hook(size_t index, T newFn) {
        if (!newFn) return (T)0;

        if (m_inPlace) {
            if (!m_vtable) return (T)0;

            
            uintptr_t* slot = &m_vtable[index];
            DWORD oldProtect = 0;
            if (!VirtualProtect(slot, sizeof(uintptr_t), PAGE_EXECUTE_READWRITE, &oldProtect))
                return (T)0;

            m_originalSlot = *slot;
            m_hookedIndex = index;
            *slot = (uintptr_t)newFn;
            VirtualProtect(slot, sizeof(uintptr_t), oldProtect, &oldProtect);
            return (T)m_originalSlot;
        }

        if (!m_newVMT || !m_originalVMT || index >= m_vmtSize)
            return (T)0;

        
        m_newVMT[index] = (uintptr_t)newFn;
        return (T)m_originalVMT[index];
    }

    void Unhook() {
        if (m_inPlace) {
            if (m_vtable && m_originalSlot) {
                uintptr_t* slot = &m_vtable[m_hookedIndex];
                DWORD oldProtect = 0;
                if (VirtualProtect(slot, sizeof(uintptr_t), PAGE_EXECUTE_READWRITE, &oldProtect)) {
                    *slot = m_originalSlot;
                    VirtualProtect(slot, sizeof(uintptr_t), oldProtect, &oldProtect);
                }
            }
            m_vtable = nullptr;
            m_originalSlot = 0;
            m_hookedIndex = 0;
            m_inPlace = false;
            return;
        }
        if (m_instance && m_originalVMT && m_newVMT) {
            *m_instance = m_originalVMT;
            delete[] m_newVMT;
            m_newVMT = nullptr;
            m_originalVMT = nullptr;
            m_instance = nullptr;
            m_vmtSize = 0;
        }
    }

    template<typename T>
    T GetOriginal(size_t index) {
        if (m_inPlace) return (T)m_originalSlot;
        if (!m_originalVMT || index >= m_vmtSize) return (T)0;
        return (T)m_originalVMT[index];
    }
};
