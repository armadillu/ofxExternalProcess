#pragma once

#include "ofMain.h"
#include "ofxExternalProcess.h"
#include <cstdint>

class ofApp : public ofBaseApp{

public:
	void setup() override;
	void update() override;
	void draw() override;

	void keyPressed(std::int32_t key) override;
	void keyReleased(std::int32_t key) override{}
	void mouseMoved(std::int32_t x, std::int32_t y) override{}
	void mouseDragged(std::int32_t x, std::int32_t y, std::int32_t button) override{}
	void mousePressed(std::int32_t x, std::int32_t y, std::int32_t button) override;
	void mouseReleased(std::int32_t x, std::int32_t y, std::int32_t button) override{}
	void windowResized(std::int32_t w, std::int32_t h) override{}


	ofxExternalProcess lsProc;
	ofxExternalProcess pingProc;
};
