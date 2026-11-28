//
// Created by David Ding on 3/29/25.
//

#ifndef KVSWORKERINFO_H
#define KVSWORKERINFO_H

#include <string>
#include <chrono>

class KVScoordinator;

inline long long currentTimeMillis() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()
	).count();
}

class WorkerInfo {
private:
	std::string id;
	std::string ip;
	std::string port;
	std::string stub_port;
	std::string storage;
	bool active;
	long last_ping;

public:
	WorkerInfo(std::string id, std::string ip, std::string port, std::string stub_port, std::string storage, bool active)
		: id(id), ip(ip), port(port), stub_port(stub_port), storage(storage), last_ping(currentTimeMillis()), active(active) {};
	std::string getId() const { return id;}
	std::string getIp() const { return ip;}
	std::string getPort() const { return port;}
	std::string getStubPort() const { return stub_port;}
	std::string getStorage() const { return storage;}
	bool isActive() const { return active;}
	long getLastPing() const { return last_ping;}
	void setIp(std::string ip) { this->ip = ip;}
	void setPort(std::string port) { this->port = port;}
	void setStatus(bool active) { this->active = active;}
	void setLastPing(long val) { last_ping = val;}
};

#endif //KVSWORKERINFO_H