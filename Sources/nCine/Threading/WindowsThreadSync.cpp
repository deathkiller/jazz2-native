#if defined(WITH_THREADS)

#include "ThreadSync.h"

#if defined(DEATH_TARGET_WINDOWS)

namespace nCine
{
	///////////////////////////////////////////////////////////
	// Mutex CLASS
	///////////////////////////////////////////////////////////

	Mutex::Mutex()
	{
		::InitializeCriticalSection(&_handle);
	}

	Mutex::~Mutex()
	{
		::DeleteCriticalSection(&_handle);
	}

	void Mutex::Lock()
	{
		::EnterCriticalSection(&_handle);
	}

	void Mutex::Unlock()
	{
		::LeaveCriticalSection(&_handle);
	}

	int Mutex::TryLock()
	{
		return ::TryEnterCriticalSection(&_handle);
	}

	///////////////////////////////////////////////////////////
	// CondVariable CLASS
	///////////////////////////////////////////////////////////

	CondVariable::CondVariable()
		: _handle(CONDITION_VARIABLE_INIT)
	{
	}

	CondVariable::~CondVariable()
	{
	}

	void CondVariable::Wait(Mutex& mutex)
	{
		::SleepConditionVariableCS(&_handle, &mutex._handle, INFINITE);
	}

	void CondVariable::Signal()
	{
		::WakeConditionVariable(&_handle);
	}

	void CondVariable::Broadcast()
	{
		::WakeAllConditionVariable(&_handle);
	}

	///////////////////////////////////////////////////////////
	// ReadWriteLock CLASS
	///////////////////////////////////////////////////////////

	ReadWriteLock::ReadWriteLock() : _rwlock(SRWLOCK_INIT)
	{
	}

	ReadWriteLock::~ReadWriteLock()
	{
	}
}

#endif

#endif