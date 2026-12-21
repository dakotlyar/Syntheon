-- SPDX-License-Identifier: GPL-3.0-or-later
-- Only validated CLI test and sub-test IDs. NULL leaves older and GUI runs unchanged.
ALTER TABLE runs ADD COLUMN requested_json TEXT;
