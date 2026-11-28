//
// Created by David Ding on 4/8/25.
//

#ifndef KVSTABLET_H
#define KVSTABLET_H

#include <iostream>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "KVSrow.h"

const std::vector<uint8_t> ROW_SEPARATOR = std::vector<uint8_t>(std::begin("\n"), std::end("\n") - 1);

namespace KVS {

class Tablet {
    private:
        std::unordered_map<std::string, std::shared_ptr<Row> > row_map;
        std::mutex tablet_lock;

    public:
        std::unordered_map<std::string, std::shared_ptr<Row> > getRowMap() {
            std::lock_guard<std::mutex> lock(tablet_lock);
            return row_map;
        }

        void putCell(std::string& row_key, std::string& col_key, std::string& value) {
            std::shared_ptr<Row> row;

			std::lock_guard<std::mutex> lock(tablet_lock);
			if (row_map.find(row_key) == row_map.end()) {
				row = std::make_shared<Row>(row_key);
                row_map[row_key] = row;
			} else {
                row = row_map[row_key];
			}

            std::vector<uint8_t> cell_data(value.begin(), value.end());
            Cell cell = Cell(cell_data);

            row->put(col_key, cell);
        }

        std::shared_ptr<Cell> getCell(std::string row_key, std::string col_key) {
            std::lock_guard<std::mutex> lock(tablet_lock);
            if (row_map.find(row_key) != row_map.end()) {
                std::shared_ptr<Row> row = row_map[row_key];
                std::shared_ptr<Cell> cell = row->get(col_key);
                if (cell != nullptr) {
                    return cell;
                } else {
                    return nullptr;
                }
            } else {
                return nullptr;
            }
        };

        bool cPut(std::string row_key, std::string col_key, std::string expected_val, std::string actual_val) {
            std::shared_ptr<Row> row;

            std::lock_guard<std::mutex> lock(tablet_lock);
            if (row_map.find(row_key) == row_map.end()) {
                return false;
            }
            row = row_map[row_key];

            std::shared_ptr<Cell> cell = row->get(col_key);
            if (cell == nullptr) {
                return false;
            }
            if (cell->value != std::vector<uint8_t>(expected_val.begin(), expected_val.end())) {
                return false;
            }
            // Row::get returns a copy, so write the new value back through put
            Cell updated(std::vector<uint8_t>(actual_val.begin(), actual_val.end()));
            row->put(col_key, updated);
            return true;
        }

        bool delCell(std::string row_key, std::string col_key) {
            std::shared_ptr<Row> row;

            std::lock_guard<std::mutex> lock(tablet_lock);
            if (row_map.find(row_key) == row_map.end()) {
                return false;
            }
            row = row_map[row_key];

		bool success = row->del(col_key);
                if (!success) {
                    return false;
                }
		if (row->getCellMap().empty()) {
                row_map.erase(row_key);
            }
            return true;
        }

        void doCheckPoint(std::ostream& snap) {
            std::lock_guard<std::mutex> lock(tablet_lock);

            // Add magic number to identify the checkpoint file
            const uint32_t magic = 0x54414244; // "TABD"
            snap.write(reinterpret_cast<const char*>(&magic), sizeof(magic));

            // First count non-empty rows
            uint32_t row_count = 0;
            for (const auto &p : row_map) {
                if (!p.second->getCellMap().empty()) ++row_count;
            }

            snap.write(reinterpret_cast<const char*>(&row_count), sizeof(row_count));

            std::cout << "[CHECKPOINT] Writing " << row_count << " rows" << std::endl;

            for (const auto& row_pair : row_map) {
                const std::string& row_key = row_pair.first;
                const std::shared_ptr<Row>& row = row_pair.second;

                if (row->getCellMap().empty()) continue; // skip tombstoned rows

                uint32_t row_key_len = row_key.length();
                snap.write(reinterpret_cast<const char*>(&row_key_len), sizeof(row_key_len));
                snap.write(row_key.c_str(), row_key_len);

                row->doCheckPoint(snap);
            }
        }

        void loadFromCheckPoint(std::istream& snap) {
            // Read magic number to identify the checkpoint file
            uint32_t magic;
            snap.read(reinterpret_cast<char*>(&magic), sizeof(magic));

            if (magic != 0x54414244) {
                throw std::runtime_error("Invalid tablet magic number in checkpoint");
            }

            // Read row count
            uint32_t row_count;
            snap.read(reinterpret_cast<char*>(&row_count), sizeof(row_count));

            std::cout << "[RECOVERY] Loading " << row_count << " rows" << std::endl;

            std::lock_guard<std::mutex> lock(tablet_lock);
            row_map.clear();

            for (uint32_t i = 0; i < row_count; i++) {
                // Read row key length and key
                uint32_t key_len;
                snap.read(reinterpret_cast<char*>(&key_len), sizeof(key_len));

                if (key_len > 10000) { // Additional check for key length
                    throw std::runtime_error("Invalid row key length: " + std::to_string(key_len));
                }

                std::string row_key(key_len, '\0');
                snap.read(&row_key[0], key_len);

                // Create a new Row object
                auto row = std::make_shared<Row>(row_key);
                row->loadFromCheckPoint(snap);

                // Insert the row into the map
                if (!row->getCellMap().empty())
                    row_map[row_key] = row;
            }
        }

        std::shared_ptr<Row> getCellRow(const std::string& key) {
            std::lock_guard<std::mutex> lock(tablet_lock);
            auto it = row_map.find(key);
            return it == row_map.end() ? nullptr : it->second;
        }

        void clear() {
            std::lock_guard<std::mutex> lock(tablet_lock);
            row_map.clear();
        }

        // Remove entire row (used to trim data when node no longer responsible)
        void removeRow(const std::string& row_key) {
            std::lock_guard<std::mutex> lock(tablet_lock);
            row_map.erase(row_key);
        }

        bool hasRow(const std::string& row_key) {
            std::lock_guard<std::mutex> lock(tablet_lock);
            return row_map.count(row_key) > 0;
        }

        // Install a row copied from another node during recovery
        void replaceRow(const std::string& row_key, const std::shared_ptr<Row>& row) {
            std::lock_guard<std::mutex> lock(tablet_lock);
            if (row->getCellMap().empty()) {
                row_map.erase(row_key);
            } else {
                row_map[row_key] = row;
            }
        }
    };
}


#endif //KVSTABLET_H