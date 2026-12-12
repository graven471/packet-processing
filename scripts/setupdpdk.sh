#!/usr/bin/env bash
set -euo pipefail

echo "[+] Loading VFIO kernel module..."
sudo modprobe vfio-pci

echo "[+] Mounting hugepages filesystem..."
sudo mkdir -p /dev/hugepages
if ! mountpoint -q /dev/hugepages; then
    sudo mount -t hugetlbfs nodev /dev/hugepages
fi

echo "[+] Configuring hugepages (512 pages)..."
echo 512 | sudo tee /proc/sys/vm/nr_hugepages > /dev/null

echo "[+] Bringing eno1 down..."
sudo ip link set eno1 down

echo "[+] Binding PCI device 0000:02:00.0 to vfio-pci..."
sudo dpdk-devbind.py --bind=vfio-pci 0000:02:00.0

echo
echo "========================================"
echo "       DPDK DEVICE BINDING STATUS"
echo "========================================"

sudo dpdk-devbind.py --status

echo
echo "[+] DPDK setup completed successfully."
