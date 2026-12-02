//
//  ofxExternalProcess.cpp
//  LP
//
//  Created by Oriol Ferrer Mesià on 26/11/15.
//

#include "ofxExternalProcess.h"

#include "Poco/Pipe.h"
#include <algorithm>
#include <chrono>
#include <exception>
#include <functional>
#include <limits>
#include <utility>
#if defined(__APPLE__) || defined(TARGET_LINUX)
	#include <pthread.h>
#endif

using namespace std;

ofxExternalProcess::ofxExternalProcess(){
	result.who = this;
}

ofxExternalProcess::~ofxExternalProcess(){
	join();
	if(worker.joinable()){
		worker.join();
	}
}

void ofxExternalProcess::setup(string workingDir, string scriptCommand, vector<string> args){
	lock_guard<std::mutex> lock(mutex);
	settings.workingDir = std::move(workingDir);
	settings.command = std::move(scriptCommand);
	settings.args = std::move(args);
	isSetup = true;
}

void ofxExternalProcess::setSleepTimeAfterDone(std::int32_t ms){
	lock_guard<std::mutex> lock(mutex);
	settings.sleepAfterRun = ms;
}

void ofxExternalProcess::setLivePipe(OUT_PIPE pipe){
	lock_guard<std::mutex> lock(mutex);
	settings.livePipe = pipe;
}

void ofxExternalProcess::setIoBufferSize(std::size_t bufferSize){
	lock_guard<std::mutex> lock(mutex);
	settings.readBufferSize = static_cast<std::int32_t>(std::min<std::size_t>(
		std::max<std::size_t>(bufferSize, 1), (std::numeric_limits<std::int32_t>::max)()));
}

void ofxExternalProcess::setLivePipeOutputDelay(std::int32_t ms){
	lock_guard<std::mutex> lock(mutex);
	settings.readDelay = ms;
}

void ofxExternalProcess::update(){
	unique_lock<std::mutex> lock(mutex);
	if(dispatchingNotifications || completedResults.empty()){
		return;
	}

	dispatchingNotifications = true;
	const auto count = completedResults.size();
	try{
		// Defer completions created by listeners until the next update.
		for(std::size_t i = 0; i < count; ++i){
			auto finished = std::move(completedResults.front());
			completedResults.pop_front();
			lock.unlock();
			ofNotifyEvent(eventProcessEnded, finished, this);
			lock.lock();
		}
	}catch(...){
		if(!lock.owns_lock()){
			lock.lock();
		}
		dispatchingNotifications = false;
		throw;
	}
	dispatchingNotifications = false;
}

bool ofxExternalProcess::isRunning(){
	lock_guard<std::mutex> lock(mutex);
	return running;
}

string ofxExternalProcess::getStdOut(){
	lock_guard<std::mutex> lock(mutex);
	return running && activePipe != STDOUT_PIPE ? string{} : result.stdOutput;
}

string ofxExternalProcess::getStdErr(){
	lock_guard<std::mutex> lock(mutex);
	return running && activePipe != STDERR_PIPE ? string{} : result.errOutput;
}

string ofxExternalProcess::getCombinedOutput(){
	lock_guard<std::mutex> lock(mutex);
	return result.combinedOutput;
}

string ofxExternalProcess::getSmartOutput(){
	lock_guard<std::mutex> lock(mutex);
	switch(activePipe){
		case STDOUT_PIPE: return result.stdOutput;
		case STDERR_PIPE: return result.errOutput;
		case STDOUT_AND_STDERR_PIPE: return result.combinedOutput;
		case IGNORE_OUTPUT: return {};
	}
	return {};
}

ofxExternalProcess::Result ofxExternalProcess::getLastExecutionResult(){
	lock_guard<std::mutex> lock(mutex);
	if(!running){
		return result;
	}

	Result pending;
	pending.who = this;
	pending.commandFullPath = result.commandFullPath;
	return pending;
}

void ofxExternalProcess::executeBlocking(){
	execute(false);
}

void ofxExternalProcess::executeInThreadAndNotify(){
	execute(true);
}

void ofxExternalProcess::execute(bool inThread){
	unique_lock<std::mutex> lock(mutex);
	if(!isSetup || running){
		const auto reason = !isSetup ? "setup() is required before execution" : "a process is already running";
		lock.unlock();
		ofLogError("ofxExternalProcess") << reason;
		return;
	}

	// A previous worker has finished accessing this instance once it publishes its result.
	if(worker.joinable()){
		worker.join();
	}

	Result pending;
	pending.who = this;
	pending.commandFullPath = settings.command;
	packaged_task<void()> task([this, config = settings, inThread]{
		if(inThread){
#if defined(__APPLE__)
			pthread_setname_np("ofxExtProcess");
#elif defined(TARGET_LINUX)
			pthread_setname_np(pthread_self(), "ofxExtProcess");
#endif
		}
		run(config);
	});
	completion = task.get_future().share();
	result = std::move(pending);
	activePipe = settings.livePipe;
	terminationRequested = false;
	running = true;

	if(inThread){
		try{
			worker = thread(std::move(task));
		}catch(const std::exception & exc){
			finish(-1, 0.0f);
			lock.unlock();
			ofLogError("ofxExternalProcess") << "Could not start worker: " << exc.what();
		}
	}else{
		lock.unlock();
		task();
	}
}

void ofxExternalProcess::run(const Settings & config){
	const auto start = chrono::steady_clock::now();
	std::int32_t statusCode = -1;
	try{
		statusCode = runProcess(config);
	}catch(const std::exception & exc){
		ofLogError("ofxExternalProcess") << "Error running '" << config.command << "': " << exc.what();
	}

	const auto runTime = chrono::duration<float>(chrono::steady_clock::now() - start).count();
	if(config.sleepAfterRun > 0){
		ofSleepMillis(config.sleepAfterRun);
	}

	lock_guard<std::mutex> lock(mutex);
	finish(statusCode, runTime);
}

std::int32_t ofxExternalProcess::runProcess(const Settings & config){
	{
		lock_guard<std::mutex> lock(mutex);
		if(terminationRequested){
			return -1;
		}
	}

	Poco::Pipe outPipe;
	optional<Poco::Pipe> errPipe;
	if(config.livePipe == STDOUT_PIPE || config.livePipe == STDERR_PIPE){
		errPipe.emplace();
	}

	auto handle = Poco::Process::launch(config.command, config.args, config.workingDir,
									  nullptr, &outPipe, errPipe ? &*errPipe : &outPipe);
	{
		lock_guard<std::mutex> lock(mutex);
		processHandle.emplace(handle);
		if(terminationRequested){
			signalProcess(false);
		}
	}

	future<void> otherReader;
	try{
		switch(config.livePipe){
			case STDOUT_PIPE:
			case STDERR_PIPE:{
				const bool liveStdout = config.livePipe == STDOUT_PIPE;
				auto & livePipe = liveStdout ? outPipe : *errPipe;
				auto & otherPipe = liveStdout ? *errPipe : outPipe;
				auto & liveOutput = liveStdout ? result.stdOutput : result.errOutput;
				auto & otherOutput = liveStdout ? result.errOutput : result.stdOutput;
				otherReader = std::async(std::launch::async, &ofxExternalProcess::readOutput,
										 this, std::ref(otherPipe), &otherOutput, config.readBufferSize, 0);
				readOutput(livePipe, &liveOutput, config.readBufferSize, config.readDelay);
				break;
			}
			case STDOUT_AND_STDERR_PIPE:
				readOutput(outPipe, &result.combinedOutput, config.readBufferSize, config.readDelay);
				break;
			case IGNORE_OUTPUT:
				// Drain a single pipe without retaining either output stream.
				readOutput(outPipe, nullptr, 16384, 0);
				break;
		}

		const auto statusCode = waitForProcess();
		if(otherReader.valid()){
			otherReader.get();
		}
		return statusCode;
	}catch(...){
		{
			lock_guard<std::mutex> lock(mutex);
			signalProcess(true);
		}
		try{
			waitForProcess();
		}catch(const std::exception & exc){
			lock_guard<std::mutex> lock(mutex);
			processHandle.reset();
			ofLogError("ofxExternalProcess") << "Could not reap child: " << exc.what();
		}
		throw;
	}
}

void ofxExternalProcess::readOutput(Poco::Pipe & pipe, string * output,
								   std::int32_t bufferSize, std::int32_t delay){
	try{
		vector<char> buffer(bufferSize);
		std::int32_t bytesRead;
		while((bytesRead = pipe.readBytes(buffer.data(), bufferSize)) > 0){
			if(output){
				lock_guard<std::mutex> lock(mutex);
				output->append(buffer.data(), bytesRead);
			}
			if(delay > 0){
				ofSleepMillis(delay);
			}
		}
	}catch(...){
		pipe.close(Poco::Pipe::CLOSE_READ);
		lock_guard<std::mutex> lock(mutex);
		signalProcess(true);
		throw;
	}
}

std::int32_t ofxExternalProcess::waitForProcess(){
#ifdef TARGET_WIN32
	optional<Poco::ProcessHandle> handle;
	{
		lock_guard<std::mutex> lock(mutex);
		handle = processHandle;
	}
	if(!handle){
		return -1;
	}

	const std::int32_t statusCode = handle->wait();
	lock_guard<std::mutex> lock(mutex);
	processHandle.reset();
	return statusCode;
#else
	for(;;){
		{
			// Serialize reaping with kill() so we never signal a PID after reaping it.
			lock_guard<std::mutex> lock(mutex);
			if(!processHandle){
				return -1;
			}
			const std::int32_t statusCode = processHandle->tryWait();
			if(statusCode != -1){
				processHandle.reset();
				return statusCode;
			}
		}
		ofSleepMillis(10);
	}
#endif
}

void ofxExternalProcess::finish(std::int32_t statusCode, float runTime){
	result.statusCode = statusCode;
	result.runTime = runTime;
	running = false;
	completedResults.push_back(result);
}

void ofxExternalProcess::join(std::int64_t milliseconds){
	shared_future<void> finished;
	{
		lock_guard<std::mutex> lock(mutex);
		finished = completion;
	}
	if(finished.valid()){
		if(milliseconds < 0){
			finished.wait();
		}else{
			finished.wait_for(chrono::milliseconds(milliseconds));
		}
	}
}

void ofxExternalProcess::kill(){
	lock_guard<std::mutex> lock(mutex);
	if(running){
		terminationRequested = true;
		signalProcess(false);
	}
}

void ofxExternalProcess::signalProcess(bool force){
	if(!processHandle){
		return;
	}
	try{
#ifndef TARGET_WIN32
		if(!force){
			Poco::Process::requestTermination(processHandle->id());
			return;
		}
#else
		(void) force;
#endif
		// The PID remains reserved while we own the handle or the child is unreaped.
		// Killing by handle on Windows would close the handle used by wait().
		Poco::Process::kill(processHandle->id());
	}catch(const std::exception & exc){
		ofLogError("ofxExternalProcess") << "Could not terminate child: " << exc.what();
	}
}
