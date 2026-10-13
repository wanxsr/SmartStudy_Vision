// ===== 迟到结果守卫：异步生成器共用的"代次"计数。
//        stop()/取消时 invalidate() 作废所有在途代次；开始新工作时 next() 取新代次，
//        回调携带的旧代次经 isValid() 判废后静默丢弃。
//        summarygenerator / clipfinder / textpolisher 原各自手写同一模式，收敛到此类。
#ifndef GENERATIONGUARD_H
#define GENERATIONGUARD_H

#include <atomic>

class GenerationGuard
{
public:
    int next() { return ++m_generation; }      // 开始新一次工作：取新代次
    void invalidate() { ++m_generation; }      // stop/取消：作废所有在途代次
    int current() const { return m_generation.load(); }
    bool isValid(int gen) const { return gen == m_generation.load(); }

private:
    std::atomic<int> m_generation { 0 };
};

#endif // GENERATIONGUARD_H
