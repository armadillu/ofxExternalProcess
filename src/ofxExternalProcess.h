//
//  ofxExternalProcess.h
//  LP
//
//  Created by Oriol Ferrer Mesià on 26/11/15.
//

#pragma once

#include "ofMain.h"
#include "Poco/Process.h"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class ofxExternalProcess{

public:

	enum OUT_PIPE{
		STDOUT_PIPE,
		STDERR_PIPE,
		STDOUT_AND_STDERR_PIPE,
		IGNORE_OUTPUT
	};

	struct Result{
		ofxExternalProcess * who = nullptr;
		std::string commandFullPath;
		std::int32_t statusCode = -1;
		std::string stdOutput;
		std::string errOutput;
		std::string combinedOutput;
		float runTime = 0.0f;
	};

	ofxExternalProcess();
	~ofxExternalProcess();

	// Configuration applies to the next execution.
	void setup(std::string workingDir, std::string scriptCommand, std::vector<std::string> args);
	void setSleepTimeAfterDone(std::int32_t ms);
	void setLivePipe(OUT_PIPE pipe);
	void setIoBufferSize(std::size_t bufferSize);

	// Delay between reads from the stream selected for live output.
	void setLivePipeOutputDelay(std::int32_t ms);

	// Call on the app thread to deliver completed results.
	void update();
	bool isRunning();

	// During execution only the selected live output is available. Afterward the
	// captured streams are available separately, or in one string in combined mode.
	std::string getStdOut();
	std::string getStdErr();
	std::string getCombinedOutput();
	std::string getSmartOutput();

	void executeBlocking();
	void executeInThreadAndNotify();

	void kill();
	// Wait for the current execution, with a negative timeout meaning indefinitely.
	void join(std::int64_t milliseconds = -1);

	ofEvent<Result> eventProcessEnded;

	// During execution, returns the command and a status of -1 until the result is ready.
	Result getLastExecutionResult();

private:

	struct Settings{
		std::string workingDir;
		std::string command;
		std::vector<std::string> args;
		OUT_PIPE livePipe = STDOUT_PIPE;
		std::int32_t readBufferSize = 32;
		std::int32_t readDelay = 0;
		std::int32_t sleepAfterRun = 0;
	};

	void execute(bool inThread);
	void run(const Settings & settings);
	std::int32_t runProcess(const Settings & settings);
	void readOutput(Poco::Pipe & pipe, std::string * output, std::int32_t bufferSize, std::int32_t delay);
	std::int32_t waitForProcess();
	// The caller must hold mutex while accessing the handle or publishing a result.
	void signalProcess(bool force);
	void finish(std::int32_t statusCode, float runTime);

	std::mutex mutex;
	Settings settings;
	OUT_PIPE activePipe = STDOUT_PIPE;
	bool isSetup = false;
	bool running = false;
	bool terminationRequested = false;
	bool dispatchingNotifications = false;
	Result result;
	std::deque<Result> completedResults;
	std::optional<Poco::ProcessHandle> processHandle;
	std::shared_future<void> completion;
	std::thread worker;
};
