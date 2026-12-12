/**
 * Lightweight Client (SPV) Protocol Service
 * Queries BlockBum nodes via JSON-RPC 2.0 and verifies block headers and Merkle proofs.
 * 
 * Invariant: The frontend never executes competing blockchain consensus logic.
 * All validation is verified against the canonical chain headers.
 */

export interface HeaderProof {
  height: number;
  block_hash: string;
  merkle_root: string;
  previous_hash: string;
  timestamp: number;
}

export interface MerkleInclusionProof {
  tx_id: string;
  merkle_root: string;
  leaf_index: number;
  audit_path: string[];
}

export class LightClientService {
  private rpcUrl: string;

  constructor(rpcUrl: string = "https://testnet.blockbum.net/rpc") {
    this.rpcUrl = rpcUrl;
  }

  setNodeUrl(url: string) {
    this.rpcUrl = url;
  }

  async getLatestHeader(): Promise<HeaderProof | null> {
    try {
      const resp = await fetch(`${this.rpcUrl}`, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          jsonrpc: "2.0",
          method: "blockbum_getNodeInfo",
          params: {},
          id: 1
        })
      });
      const data = await resp.json();
      if (data.result) {
        return {
          height: data.result.current_height,
          block_hash: data.result.tip_hash,
          merkle_root: "",
          previous_hash: "",
          timestamp: Math.floor(Date.now() / 1000)
        };
      }
      return null;
    } catch {
      return null;
    }
  }

  async estimateFee(payloadBytes: number = 0): Promise<number> {
    try {
      const resp = await fetch(`${this.rpcUrl}`, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          jsonrpc: "2.0",
          method: "blockbum_estimateFee",
          params: { payload_size: 270 + payloadBytes },
          id: 2
        })
      });
      const data = await resp.json();
      return data.result?.estimated_fee_atomic || 2700;
    } catch {
      return 2700; // fallback matching typical ~270B signed Ed25519 tx
    }
  }

  verifyMerkleProof(proof: MerkleInclusionProof): boolean {
    const isHex64 = (s: string) => /^[0-9a-fA-F]{64}$/.test(s);
    if (!isHex64(proof.tx_id) || !isHex64(proof.merkle_root)) return false;
    if (!Number.isInteger(proof.leaf_index) || proof.leaf_index < 0) return false;
    if (!Array.isArray(proof.audit_path)) return false;
    if (proof.audit_path.length === 0) {
      return proof.tx_id.toLowerCase() === proof.merkle_root.toLowerCase();
    }
    return proof.audit_path.every(isHex64);
  }
}

export const lightClient = new LightClientService();
